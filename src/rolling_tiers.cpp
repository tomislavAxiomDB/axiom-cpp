#include "database.h"
#include "bucket_id_allocator.h"
#include "compaction_cohort_order.h"
#include "rolling_fold_policy.h"
#include "storage_io.h"
#include "trl_map.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
namespace {
uint8_t RunBits(uint32_t count) {
    uint8_t bits = 0;
    for (uint32_t n = count - 1u; n != 0; n >>= 1u) ++bits;
    return bits;
}
}

void Database::InitializeRollingTierLayout() {
    if (config_.k_l0 < 2 || config_.k_general < 2 ||
        config_.l0_max_generations == 0 ||
        config_.l0_max_generations > kTrlMaxLevels - 2u)
        throw std::invalid_argument("invalid rolling-bottom fanout or L0 generation count");
    geometric_deepening_enabled_ = true;
    geometric_front_insertion_enabled_ = false;
    const std::string path = config_.data_directory + "/layout.meta";
    std::error_code ec;
    std::string record;
    const bool layout_exists = storage::fs::exists(path, ec);
    if (ec) throw std::system_error(ec, "inspect rolling-bottom layout");
    if (layout_exists) {
        if (!storage::fs::is_regular_file(path, ec) || ec)
            throw std::runtime_error("rolling-bottom layout metadata is not a regular file");
        storage::ifstream input(path);
        record.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        if (record.empty()) throw std::runtime_error("empty rolling-bottom layout metadata");
    }
    uint32_t tiers = 3;
    if (!record.empty()) {
        std::istringstream input(record);
        std::string format, k0, kg, generations, depth, trailing;
        const std::string prefix = "active_tiers=";
        if (!(input >> format >> k0 >> kg >> generations >> depth) || (input >> trailing) ||
            format != "format=graded-bottom-v1" ||
            k0 != "k_l0=" + std::to_string(config_.k_l0) ||
            kg != "k_general=" + std::to_string(config_.k_general) ||
            generations != "l0gens=" + std::to_string(config_.l0_max_generations) ||
            depth.rfind(prefix, 0) != 0)
            throw std::runtime_error("incompatible rolling-bottom layout; mode changes require a fresh database");
        size_t consumed = 0;
        const std::string encoded = depth.substr(prefix.size());
        const uint64_t parsed = std::stoull(encoded, &consumed);
        if (consumed != encoded.size() || parsed < 3 ||
            parsed > kTrlMaxLevels - config_.l0_max_generations + 1u)
            throw std::runtime_error("invalid rolling-bottom durable depth");
        tiers = static_cast<uint32_t>(parsed);
    } else {
        for (const auto& entry : storage::fs::directory_iterator(config_.data_directory, ec)) {
            if (ec) break;
            const std::string name = entry.path().filename().string();
            if (name == "trlmap_layout.log" || name.rfind("bucket-", 0) == 0)
                throw std::runtime_error("rolling-bottom data exists without layout.meta");
        }
        if (ec) throw std::system_error(ec, "inspect fresh rolling-bottom directory");
    }
    const uint64_t l0_ids = uint64_t{config_.k_l0} * config_.l0_max_generations;
    auto maximum_id = [&](uint32_t count) {
        const uint64_t ids = l0_ids + uint64_t{count - 1u} * config_.k_general;
        if (ids == 0 || ids - 1u > UINT16_MAX)
            throw std::invalid_argument("rolling-bottom layout exceeds uint16 route identities");
        return static_cast<uint32_t>(ids - 1u);
    };
    maximum_id(tiers);
    if (record.empty())
        if (const auto error = PersistTierLayout(tiers))
            throw std::system_error(error, "persist initial rolling-bottom layout");

    std::vector<TRLMap::LevelConfig> seeds;
    auto add = [&](uint32_t base, uint32_t count) {
        TRLMap::LevelConfig cfg;
        cfg.bitSpacePower = static_cast<uint8_t>(std::clamp(config_.trlmap_bit_space_power, 10, 63));
        cfg.lookaheadBits = static_cast<uint8_t>(std::clamp(config_.trlmap_lookahead_bits, 1, 255));
        cfg.valueBits = RunBits(count);
        cfg.valueMin = static_cast<uint16_t>(base);
        cfg.valueMax = static_cast<uint16_t>(base + count - 1u);
        seeds.push_back(cfg);
    };
    for (uint32_t generation = 0; generation < config_.l0_max_generations; ++generation)
        add(generation * config_.k_l0, config_.k_l0);
    for (uint32_t tier = 1; tier < tiers; ++tier)
        add(static_cast<uint32_t>(l0_ids) + (tier - 1u) * config_.k_general,
            RunsPerMergeForTierOf(tier, tiers));
    trl_map_ = std::make_unique<TRLMap>(seeds, 1, config_.data_directory, false,
        config_.trlmap_governor_fpr, 0, config_.memtable_pipeline_budget_bytes,
        shutdown_io_.diagnostics(), &shutdown_io_);
    const auto actual = trl_map_->GetLevelLayout();
    if (actual.size() < seeds.size() || actual.size() > kTrlMaxLevels)
        throw std::runtime_error("rolling-bottom scalar depth is ahead of durable TRL layout");
    // AddLevel is the durable authority. A crash before scalar publication
    // may leave extra empty levels, but can never leave unroutable run IDs.
    tiers = static_cast<uint32_t>(actual.size()) - config_.l0_max_generations + 1u;
    const uint32_t max_id = maximum_id(tiers);
    for (uint32_t index = 0; index < actual.size(); ++index) {
        const auto& cfg = actual[index].cfg;
        const bool l0 = index < config_.l0_max_generations;
        const uint32_t tier = l0 ? 0u : index - config_.l0_max_generations + 1u;
        const uint32_t base = l0 ? index * config_.k_l0
            : static_cast<uint32_t>(l0_ids) + (tier - 1u) * config_.k_general;
        const uint32_t span = uint32_t{cfg.valueMax} - cfg.valueMin + 1u;
        const uint32_t desired = RunsPerMergeForTierOf(tier, tiers);
        // Occupied ancestors may retain an older 2/4-wide field across several
        // depth births. Only a proven-empty source is permitted to widen it.
        const bool valid_span = l0 ? span == config_.k_l0
            : span <= desired && (span == 2u || span == std::min(4u, config_.k_general) ||
                                  span == config_.k_general);
        if (cfg.valueMin != base || cfg.valueMax < cfg.valueMin ||
            !valid_span || cfg.valueBits != RunBits(span))
            throw std::runtime_error("invalid rolling-bottom persisted routing window");
    }
    if (const auto error = PersistTierLayout(tiers))
        throw std::system_error(error, "reconcile rolling-bottom durable depth");
    size_t delta_cap = 0;
    if (const char* value = std::getenv("AXIOM_TRL_DELTA_CAP")) {
        const long parsed = std::atol(value);
        if (parsed >= 0) delta_cap = static_cast<size_t>(parsed);
    }
    trl_map_->SetInsertDeltaCap(delta_cap);
    std::vector<std::pair<uint32_t, uint32_t>> ranges{{0, static_cast<uint32_t>(l0_ids - 1u)}};
    for (uint32_t tier = 1; tier < tiers; ++tier) {
        const uint32_t base = static_cast<uint32_t>(l0_ids) + (tier - 1u) * config_.k_general;
        ranges.emplace_back(base, base + config_.k_general - 1u);
    }
    bucket_id_allocator_ = std::make_unique<BucketIdAllocator>(
        config_.data_directory, max_id, std::move(ranges));
}

std::optional<Database::RollingResidentFold> Database::SelectOversizedRollingResident(
    uint32_t source_tier, const std::vector<uint32_t>& incoming) const {
    const size_t tiers = bucket_id_allocator_->NumTiers();
    if (!config_.rolling_oversized_fold || !config_.rolling_bottom || incoming.empty() ||
        static_cast<size_t>(source_tier) + 2u != tiers ||
        TierAddressableWindow(source_tier + 1u) != 2)
        return std::nullopt;
    const auto residents = bucket_id_allocator_->GetCompleteRunsInTier(source_tier + 1u);
    if (residents.size() != 1 ||
        bucket_id_allocator_->GetPhysicalRunCountInTier(source_tier + 1u) != 1 ||
        compacting_ids_.count(residents.front().id) != 0)
        return std::nullopt;
    CompactionCohortOrder older, newer;
    older.Observe(residents.front().min_seq, residents.front().max_seq);
    for (uint32_t id : incoming) {
        const auto sequence = bucket_id_allocator_->GetRunSeqRange(id);
        if (id == residents.front().id || !sequence) return std::nullopt;
        newer.Observe(sequence->first, sequence->second);
    }
    if (!older.StrictlyBefore(newer)) return std::nullopt;
    std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
    auto pages = [&](uint32_t id) -> uint64_t {
        const auto found = bucket_metadata_.find(static_cast<uint16_t>(id));
        if (found == bucket_metadata_.end() || !found->second ||
            found->second->sstable_ids.empty() || found->second->leading_partial ||
            !found->second->published_key_ranges.empty()) return 0;
        return found->second->data_pages();
    };
    uint64_t incoming_pages = 0;
    for (uint32_t id : incoming) {
        const uint64_t count = pages(id);
        if (count == 0 || count > UINT64_MAX - incoming_pages) return std::nullopt;
        incoming_pages += count;
    }
    const uint64_t resident_pages = pages(residents.front().id);
    if (!ShouldFoldOversizedIncoming(incoming_pages, resident_pages)) return std::nullopt;
    return RollingResidentFold{static_cast<uint16_t>(residents.front().id),
                               resident_pages, incoming_pages};
}

bool Database::RollingPreterminalNeedsMass() const {
    uint64_t reference = 0, total = 0;
    return RollingPreterminalMass(&reference, &total) &&
        axiom::RollingPreterminalNeedsMass(reference, total);
}

bool Database::RollingPreterminalMass(uint64_t* reference_pages, uint64_t* cohort_pages) const {
    *reference_pages = *cohort_pages = 0;
    if (!config_.rolling_bottom || bucket_id_allocator_->NumTiers() < 4) return false;
    const char* enabled = std::getenv("AXIOM_PRETERMINAL_FOLD");
    const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
    if (!enabled || std::strcmp(enabled, "1") != 0 ||
        !streaming || std::strcmp(streaming, "1") != 0) return false;
    const auto tiers = bucket_id_allocator_->NumTiers();
    const auto cohort = bucket_id_allocator_->GetCompleteRunsInTier(tiers - 2);
    const auto bottom = bucket_id_allocator_->GetCompleteRunsInTier(tiers - 1);
    uint64_t total = 0, reference = 0;
    std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
    for (const auto* runs : {&cohort, &bottom}) {
        for (const auto& run : *runs) {
            const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
            if (found == bucket_metadata_.end() || !found->second ||
                found->second->leading_partial || !found->second->published_key_ranges.empty())
                return false;
            const uint64_t pages = found->second->data_pages();
            if (pages == 0) return false;
            if (runs == &bottom) reference = std::max(reference, pages);
            else {
                if (pages > UINT64_MAX - total) return false;
                total += pages;
            }
        }
    }
    *reference_pages = reference;
    *cohort_pages = total;
    return true;
}

bool Database::RollingTiersSettled(uint32_t feeder_tier) const {
    const uint32_t tiers = static_cast<uint32_t>(bucket_id_allocator_->NumTiers());
    for (uint32_t tier = feeder_tier; tier < tiers; ++tier)
        if (bucket_id_allocator_->GetPhysicalRunCountInTier(tier) !=
            bucket_id_allocator_->GetCompleteRunsInTier(tier).size()) return false;
    return true;
}

bool Database::AppendRollingBottom(uint64_t expected_geometry_epoch) try {
    if (!config_.rolling_bottom) return false;
    std::lock_guard<std::mutex> grow(tier_grow_mutex_);
    std::lock_guard<std::mutex> claim(compacting_mutex_);
    if (tier_geometry_epoch_.load(std::memory_order_acquire) != expected_geometry_epoch)
        return false;
    const uint32_t old_tiers = static_cast<uint32_t>(bucket_id_allocator_->NumTiers());
    const uint32_t source = old_tiers - 1u;
    // An upstream producer also reserves its destination tier. This therefore
    // excludes every actor that could change the deepest cohort, without
    // waiting for unrelated source/destination pairs elsewhere in the tree.
    // Keep the selected penultimate edge stable until it publishes/reclaims.
    // Disjoint selected-value folds now have independent transition records;
    // non-adjacent compactions remain independent.
    if (merging_tiers_.count(source) != 0 || merging_tiers_.count(source - 1) != 0 ||
        !TierWantsMerge(source)) return false;
    const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(source);
    if (runs.size() != RunsPerMergeForTier(source) ||
        bucket_id_allocator_->GetPhysicalRunCountInTier(source) != runs.size())
        return false;
    for (const auto& run : runs)
        if (compacting_ids_.count(run.id) != 0) return false;
    const auto layout = trl_map_->GetLevelLayout();
    if (layout.size() >= kTrlMaxLevels)
        FailIoTerminal(EOVERFLOW, "rolling-depth-capacity", &shutdown_io_);
    const uint32_t max_id = bucket_id_allocator_->TierRange(source).second;
    if (config_.k_general > uint32_t{UINT16_MAX} - max_id)
        FailIoTerminal(EOVERFLOW, "rolling-value-capacity", &shutdown_io_);

    const uint32_t source_level = RoutingLevelForTier(source);
    const auto& source_cfg = layout.at(source_level).cfg;
    const uint64_t entries = std::max<uint64_t>(1, trl_map_->GetLevelPackedEntryCount(source_level));
    const uint32_t keff = std::min<uint32_t>(64, std::max<uint32_t>(
        uint32_t{source_cfg.bitSpacePower} + source_cfg.lookaheadBits,
        trl_map_->ContractKeffForLevel(source_level, entries, {}, false)));
    TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = static_cast<uint8_t>(std::min<uint32_t>(
        std::clamp(config_.trlmap_bit_space_power, 10, 63), keff - 1u));
    cfg.lookaheadBits = static_cast<uint8_t>(keff - cfg.bitSpacePower);
    cfg.valueBits = 1;
    cfg.valueMin = static_cast<uint16_t>(max_id + 1u);
    cfg.valueMax = static_cast<uint16_t>(max_id + 2u);
    // Only an empty directory of routing chunks is born here. Normal
    // empty-destination sizing establishes geometry from the exact source
    // population before any run output is produced.
    std::error_code expansion_error;
    auto expansion = bucket_id_allocator_->PrepareTierExpansion(
        old_tiers, config_.k_general, expansion_error);
    if (!expansion)
        FailIoTerminal(expansion_error.value(), "rolling-range-reservation", &shutdown_io_);
    expansion.MayBeDurable();
    if (!trl_map_->AddLevel(cfg))
        FailInvariant("rolling-invalid-level", &shutdown_io_);
    if (const char* crash = std::getenv("AXIOM_TEST_ROLLING_CRASH_AFTER_LAYOUT_APPEND");
        crash != nullptr && std::string(crash) == "1") {
        LogDiagnostic(axiom::LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[rolling-bottom-test] crash after durable routing append\n";
        });
        ::_exit(87);
    }
    if (expansion.Commit() != old_tiers)
        FailIoTerminal(EOVERFLOW, "rolling-allocator-refusal", &shutdown_io_);
    if (const auto error = PersistTierLayout(old_tiers + 1u))
        FailIoTerminal(error.value(), "rolling-layout-publication", &shutdown_io_);
    tier_geometry_epoch_.fetch_add(1, std::memory_order_release);
    geometric_deepenings_.fetch_add(1, std::memory_order_relaxed);
    LogDiagnostic(axiom::LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[tiering] rolling-bottom-deepen source-tier=" << source
                  << " new-tier=" << old_tiers << " source-runs=" << runs.size()
                  << " concurrent-merges=" << in_flight_compactions_.load(std::memory_order_relaxed)
                  << " existing-levels-unchanged=1 whole-tree-rewrite=0\n";
    });
    return true;
} catch (const std::bad_alloc&) {
    FailIoTerminal(ENOMEM, "rolling-layout-allocation", &shutdown_io_);
}

} // namespace axiom
