#include "database.h"
#include "record_format.h"
#include "bucket_id_allocator.h"
#include "compaction.h"
#include "flush.h"
#include "sorted_run_reader.h"
#include "trl_map.h"
#include "trl_segment_io.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <iomanip>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <stdexcept>
#include <sstream>
#include <string>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct DatabaseDeleteTestPeer {
    static auto Tiers(Database& db) {
        std::vector<std::pair<uint32_t, uint32_t>> result;
        for (size_t tier = 0; tier < db.bucket_id_allocator_->NumTiers(); ++tier)
            result.push_back(db.bucket_id_allocator_->TierRange(tier));
        return result;
    }
    static auto Levels(Database& db) {
        std::vector<TRLMap::LevelConfig> result;
        for (const auto& level : db.trl_map_->GetLevelLayout()) result.push_back(level.cfg);
        return result;
    }
    static bool BottomReplaced(Database& db, uint32_t old) {
        if (db.in_flight_compactions_.load() != 0) return false;
        const auto runs = db.bucket_id_allocator_->GetCompleteRunsInTier(
            db.bucket_id_allocator_->NumTiers() - 1);
        return runs.size() == 1 && runs[0].id != old;
    }
    static std::shared_ptr<const BucketMetadata> Bottom(Database& db) {
        const auto runs = db.bucket_id_allocator_->GetCompleteRunsInTier(
            db.bucket_id_allocator_->NumTiers() - 1);
        if (runs.size() != 1) return {};
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        const auto found = db.bucket_metadata_.find(runs[0].id);
        return found == db.bucket_metadata_.end() ? nullptr : found->second;
    }
    static bool BottomAdvanced(Database& db, uint64_t sequence) {
        const auto bottom = Bottom(db);
        return bottom && bottom->record_max_seq > sequence;
    }
    static uint64_t Routes(Database& db) {
        uint64_t count = 0;
        for (const auto& level : db.trl_map_->GetLevelLayout())
            count += db.trl_map_->GetLevelPackedEntryCount(level.levelIdx);
        return count;
    }
    static bool Authoritative(Database& db) { return db.trlmap_authoritative_; }
    static auto Reserve(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.Reserve(db.next_sequence_number_, lease);
    }
    static uint64_t GcBeforeAllRuns(Database& db) {
        std::vector<std::string> inputs;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            for (const auto& run : db.bucket_metadata_)
                inputs.push_back("bucket-" + std::to_string(run.first));
        }
        return db.TombstoneGcBefore(inputs);
    }
    static Memtable::PutResult PublishLate(Database& db, uint64_t sequence) {
        // Model a writer resuming after WAL completion and a set rotation.
        // No rotation can run concurrently in this phase of the fixture.
        const uint8_t key = 7, value = 42;
        auto* set = db.active_memtable_set_.load(std::memory_order_acquire);
        auto* table = MemtableSet::KeyShardEnabled()
            ? set->MemtableForHash(MemSpanHash{}({&key, 1}))
            : set->GetMemtables().front();
        return table->Put(&key, 1, &value, 1, sequence);
    }
};
} // namespace axiom

namespace {
using Bytes = std::vector<uint8_t>;
using Model = std::map<Bytes, Bytes>;
void Require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
Bytes Key(unsigned n) {
    if (n == 0) return {};
    Bytes key{static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
    if (n % 19 == 0) key.resize(4200, static_cast<uint8_t>(n));
    return key;
}
void Check(axiom::Database& db, const Model& model, unsigned key_count) {
    for (unsigned n = 0; n < key_count; ++n) {
        const Bytes key = Key(n);
        Bytes value{99};
        std::error_code error;
        const bool found = db.Get(key.data(), key.size(), value, error);
        const auto expected = model.find(key);
        if (error || found != (expected != model.end()) ||
            (found && value != expected->second)) {
            std::cerr << "Get key=" << n << " found=" << found
                      << " expected=" << (expected != model.end())
                      << " error=" << error.message() << '\n';
            Require(false, "Get differs from Put/Delete model");
        }
    }
    for (size_t limit : {size_t{1}, size_t{7}, size_t{1000}}) {
        for (unsigned start : {0u, 17u, 90u}) {
            const Bytes key = Key(start);
            std::vector<axiom::Database::ScanRecord> records;
            std::error_code error;
            Require(db.Scan(key.data(), key.size(), limit, records, error) && !error,
                    "Scan failed");
            auto expected = model.lower_bound(key);
            size_t i = 0;
            for (; i < limit && expected != model.end(); ++i, ++expected) {
                if (i >= records.size() || records[i].key != expected->first ||
                    records[i].value != expected->second) {
                    std::cerr << "Scan start=" << start << " limit=" << limit
                              << " index=" << i << " got=" << records.size() << '\n';
                    Require(false, "Scan differs from Put/Delete model");
                }
            }
            Require(records.size() == i, "Scan returned extra keys");
        }
    }
}
axiom::DatabaseConfig Config(const std::string& path, bool aligned, bool wal) {
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.disable_wal = !wal;
    c.size_tiered = true;
    c.fixed_run_size = true;
    c.align_small_records = aligned;
    c.k_l0 = 4;
    c.k_general = 4;
    c.l0_max_generations = 4;
    c.num_memtables = 2;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64;
    c.max_immutable_memtable_sets = 2;
    c.flush_backlog_slowdown_sets = 1;
    c.flush_backlog_stop_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1;
    c.merge_partitions = 1;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0;
    return c;
}
void WriteOrdering() {
    axiom::WriteSequenceDomain domain;
    axiom::WriteSequenceDomain::Lease first, second;
    std::atomic<uint64_t> clock{10};
    {
        const auto a = domain.Reserve(clock, first);
        Require(a.first() == 10 && domain.CompletedBefore(clock) == 10,
                "unfinished reservation lost");
        {
            const auto b = domain.Reserve(clock, second, 3);
            Require(b.first() == 11 && domain.CompletedBefore(clock) == 10,
                    "out of order completion boundary");
        }
        Require(domain.CompletedBefore(clock) == 10, "older writer unprotected");
    }
    Require(domain.CompletedBefore(clock) == 14, "completed prefix not advanced");
    axiom::Memtable table(1u << 20);
    const uint8_t key = 1, value = 2;
    Require(table.Put(&key, 1, &value, 1, 10) == axiom::Memtable::PutResult::kInserted, "ordered Put");
    Require(table.Put(&key, 1, &value, 0, 12, axiom::RecordType::kDelete) ==
            axiom::Memtable::PutResult::kInserted, "ordered Delete");
    Require(table.Put(&key, 1, &value, 1, 11) == axiom::Memtable::PutResult::kInserted, "late Put");
    Bytes result;
    uint64_t sequence;
    axiom::RecordType type;
    Require(table.GetWithSeq(&key, 1, result, sequence, &type) && sequence == 12 &&
            type == axiom::RecordType::kDelete && !table.Get(&key, 1, result),
            "late write resurrected a deletion");
    Require(table.GetAtSequence(&key, 1, 11, result, sequence, &type) && sequence == 11 &&
                type == axiom::RecordType::kPut && result == Bytes{value},
            "late publication was lost from immutable history");
    Require(table.GetAtSequence(&key, 1, 10, result, sequence, &type) && sequence == 10 &&
                !table.GetAtSequence(&key, 1, 9, result, sequence, &type),
            "historical lookup selected a future record");

    axiom::Memtable history(4u << 20);
    std::vector<uint64_t> order(1537);
    std::iota(order.begin(), order.end(), 100);
    std::mt19937_64 random(31);
    std::shuffle(order.begin(), order.end(), random);
    std::map<uint64_t, Bytes> versions;
    for (size_t i = 0; i < order.size(); ++i) {
        const uint64_t next = order[i];
        const bool deletion = next % 7 == 0;
        const Bytes payload = deletion ? Bytes{} : Bytes{
            static_cast<uint8_t>(next >> 8), static_cast<uint8_t>(next)};
        Require(history.Put(nullptr, 0, payload.data(), payload.size(), next,
                    deletion ? axiom::RecordType::kDelete : axiom::RecordType::kPut) ==
                    axiom::Memtable::PutResult::kInserted,
                "cannot populate version history");
        versions[next] = payload;
        if (i % 31 != 0 && i + 1 != order.size()) continue;
        for (uint64_t read : {uint64_t{99}, uint64_t{100}, uint64_t{599}, next, uint64_t{1636}}) {
            const auto upper = versions.upper_bound(read);
            const bool present = upper != versions.begin();
            const bool found = history.GetAtSequence(nullptr, 0, read, result, sequence, &type);
            Require(found == present, "historical presence mismatch");
            if (!present) continue;
            const auto expected = std::prev(upper);
            Require(sequence == expected->first && result == expected->second &&
                        axiom::IsDeletion(type) == (sequence % 7 == 0),
                    "historical value/type mismatch across index and tail");
        }
    }
    const auto latest = history.SnapshotSorted();
    Require(history.GetEntryCount() == 1 && latest.size() == 1 &&
                latest.front().sequence_number() == versions.rbegin()->first,
            "history changed the ordinary latest-only flush view");
    for (const auto& cuts : {std::vector<uint64_t>{0},
                            std::vector<uint64_t>{101, 601, 1101},
                            std::vector<uint64_t>{601, 601, 0, 9999}}) {
        axiom::VersionRetention retention(cuts);
        const auto selected = history.SnapshotSortedWithHistory(retention);
        std::set<uint64_t, std::greater<uint64_t>> wanted{versions.rbegin()->first};
        for (uint64_t cut : cuts) {
            auto next = versions.lower_bound(cut);
            if (next != versions.begin()) wanted.insert(std::prev(next)->first);
        }
        std::vector<uint64_t> found;
        for (const auto& record : selected) found.push_back(record.sequence_number());
        Require(found == std::vector<uint64_t>(wanted.begin(), wanted.end()),
                "flush history retained the wrong snapshot versions");
    }
    const axiom::VersionRetention pending({}, 1600);
    const auto selected = history.SnapshotSortedWithHistory(pending);
    Require(selected.size() == 38 && selected.front().sequence_number() == 1636 &&
                selected.back().sequence_number() == 1599,
            "uncommitted history lost its previous visible version");
    // An empty transaction snapshot still needs later insert/delete cycles
    // for conflict detection. Releasing the reader permits physical deletion.
    Require(!axiom::VersionRetention({0}).CanDropTombstone(100, 101) &&
                axiom::VersionRetention{}.CanDropTombstone(100, 101) &&
                !axiom::VersionRetention({100}).CanDropTombstone(100, 101) &&
                axiom::VersionRetention({101}).CanDropTombstone(100, 101) &&
                !pending.CanDropTombstone(1600, 1700),
            "snapshot or unfinished-write tombstone protection");
}

void DelayedWriter(const std::string& path) {
    using Peer = axiom::DatabaseDeleteTestPeer;
    const auto config = Config(path, false, false);
    const uint8_t key = 7;
    {
        axiom::Database db(config);
        const uint8_t prior_value = 3;
        Require(!db.Put(&key, 1, &prior_value, 1), "seed value before delayed writer");
        std::atomic<bool> reserved{false}, resume{false};
        uint64_t old_sequence = 0;
        auto result = axiom::Memtable::PutResult::kFull;
        std::thread delayed([&] {
            axiom::WriteSequenceDomain::Lease lease;
            const auto reservation = Peer::Reserve(db, lease);
            old_sequence = reservation.first();
            reserved.store(true, std::memory_order_release);
            while (!resume.load(std::memory_order_acquire)) std::this_thread::yield();
            result = Peer::PublishLate(db, old_sequence);
        });
        struct Join {
            std::thread& thread;
            std::atomic<bool>& resume;
            ~Join() {
                resume.store(true, std::memory_order_release);
                if (thread.joinable()) thread.join();
            }
        } join{delayed, resume};
        while (!reserved.load(std::memory_order_acquire)) std::this_thread::yield();
        std::error_code delete_error;
        std::atomic<bool> deleted{false};
        std::thread deleting([&] {
            delete_error = db.Delete(&key, 1);
            deleted.store(true, std::memory_order_release);
        });
        // A stalled older write protects GC, but must not delay this Delete's
        // acknowledgement. Cleanup releases the stall even if the check fails.
        struct JoinDelete {
            std::thread& thread;
            std::atomic<bool>& resume;
            ~JoinDelete() {
                resume.store(true, std::memory_order_release);
                if (thread.joinable()) thread.join();
            }
        } join_delete{deleting, resume};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!deleted.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        Require(deleted.load(std::memory_order_acquire),
                "independent Delete waited for an older unfinished writer");
        Require(!delete_error, "Delete while older writer is delayed");
        Bytes visible;
        std::error_code visible_error;
        Require(!db.Get(&key, 1, visible, visible_error) && !visible_error,
                "acknowledged Delete is not immediately visible");
        db.ForceFlush();
        Require(Peer::GcBeforeAllRuns(db) == old_sequence,
                "bottom coverage ignored an unfinished older reservation");
        resume.store(true, std::memory_order_release);
        delayed.join();
        deleting.join();
        Require(result == axiom::Memtable::PutResult::kInserted,
                "cannot publish delayed writer into the new set");
        Require(Peer::GcBeforeAllRuns(db) == old_sequence,
                "bottom coverage ignored an older active memtable");
        Bytes value;
        std::error_code error;
        Require(!db.Get(&key, 1, value, error) && !error,
                "late active value hid a newer persisted tombstone");
        db.ForceFlush();
        Require(Peer::GcBeforeAllRuns(db) > old_sequence,
                "completed persisted writer still pinned the GC boundary");
    }
    axiom::Database reopened(config);
    Bytes value;
    std::error_code error;
    Require(!reopened.Get(&key, 1, value, error) && !error,
            "late writer resurrected a deletion after reopen");
}

void Codec() {
    std::array<uint8_t, 10> encoded{};
    for (uint64_t n : {uint64_t{0}, uint64_t{127}, uint64_t{128}, uint64_t{16383},
                       uint64_t{16384}, uint64_t{UINT32_MAX}, UINT64_MAX}) {
        const size_t count = axiom::EncodeVarint64(encoded.data(), encoded.size(), n);
        const auto decoded = axiom::DecodeVarint64(encoded.data(), count);
        Require(decoded.first == n && decoded.second == count, "varint64 boundary");
        if (count > 1) Require(axiom::DecodeVarint64(encoded.data(), count - 1).second == 0,
                               "truncated varint64 accepted");
    }
    encoded.fill(255);
    encoded.back() = 127;
    Require(axiom::DecodeVarint64(encoded.data(), encoded.size()).second == 0,
            "overflow varint64 accepted");
    for (auto type : {axiom::RecordType::kPut, axiom::RecordType::kDelete}) {
        axiom::EncodedRecordHeader header;
        Require(header.Encode(2, 100, 0, 0, 103, type), "empty record encoding");
        Require(header.key_length[0] == 1, "empty key confused with padding");
        auto tag = axiom::DecodeVarint64(header.metadata.data(), header.metadata_bytes);
        uint64_t sequence = 0;
        axiom::RecordType decoded;
        Require(axiom::DecodeRecordTag(tag.first, 100, sequence, decoded) &&
                decoded == type && sequence == 103, "empty Put/Delete distinguished");
        Require(header.metadata[tag.second] == 0, "tombstone has no value payload");
    }
}
void Exercise(const std::string& path, bool aligned, bool wal) {
    auto config = Config(path, aligned, wal);
    Model model;
    // Legacy files remain readable while typed Delete/Put records replace them.
    {
        // Build the historical-format input without WAL retention: legacy
        // records cannot encode the sequence history required by today's WAL.
        // The typed Put/Delete rounds below retain the requested WAL mode.
        auto legacy = config;
        legacy.record_format_version = axiom::kLegacyRecordFormat;
        legacy.disable_wal = true;
        axiom::Database db(legacy);
        for (unsigned n = 1; n < 100; ++n) {
            const Bytes key = Key(n), value(23, static_cast<uint8_t>(n));
            Require(!db.Put(key.data(), key.size(), value.data(), value.size()), "legacy Put");
            model[key] = value;
        }
        db.ForceFlush();
    }
    config.record_format_version = axiom::kTypedRecordFormat;
    std::mt19937 random(61734);
    for (unsigned round = 0; round < 3; ++round) {
        axiom::Database db(config);
        Check(db, model, 100);
        for (unsigned step = 0; step < 900; ++step) {
            const Bytes key = Key(random() % 100);
            if (random() % 3 == 0) {
                Require(!db.Delete(key.data(), key.size()), "Delete");
                model.erase(key);
            } else {
                const size_t size = step % 13 == 0 ? 9000 : step % 7 == 0 ? 0 : random() % 140;
                const Bytes value(size, static_cast<uint8_t>(step));
                Require(!db.Put(key.data(), key.size(), value.data(), value.size()), "typed Put");
                model[key] = value;
            }
            if (step % 137 == 0) { db.ForceFlush(); Check(db, model, 100); }
        }
        Check(db, model, 100);
        db.ForceFlush();
        Check(db, model, 100);
    }
    {
        axiom::Database db(config);
        for (unsigned n = 0; n < 100; ++n) {
            const Bytes key = Key(n);
            Require(!db.Delete(key.data(), key.size()), "delete whole model");
        }
        model.clear();
        Check(db, model, 100);
        db.ForceFlush();
        Check(db, model, 100);
        // Empty values are live keys, including after deletion and reopen.
        const Bytes key = Key(17), value;
        Require(!db.Put(key.data(), key.size(), value.data(), value.size()), "reinsert empty Put");
        model[key] = value;
        db.ForceFlush();
    }
    { axiom::Database db(config); Check(db, model, 100); }
}

enum class BottomPath { kDefault, kRecovery, kExactResident, kExactResidentAliases };
void BottomReclamation(const std::string& path, bool keep_live, bool outside_older,
                       BottomPath route_path = BottomPath::kDefault,
                       bool range_deletions = false, unsigned deleted_keys = 32,
                       bool crash_after_output = false) {
    using Peer = axiom::DatabaseDeleteTestPeer;
    const auto range_before = axiom::GetRangeDeletionStats();
    const uint64_t deletion_sequence = deleted_keys == 32 ? 100 : deleted_keys + 100;
    const uint64_t feeder_sequence = deletion_sequence + deleted_keys + 100;
    const unsigned feeder_key = deleted_keys == 32 ? 80 : deleted_keys + 80;
    auto config = Config(path, false, false);
    config.chunk_num_pages = 1;
    config.merge_partitions = 4;
    std::vector<std::pair<uint32_t, uint32_t>> tiers;
    std::vector<axiom::TRLMap::LevelConfig> levels;
    {
        axiom::Database db(config);
        tiers = Peer::Tiers(db);
        levels = Peer::Levels(db);
        db.Shutdown();
    }
    Require(tiers.size() >= 4, "bottom fixture topology");
    const bool recovered_bottom = route_path == BottomPath::kRecovery;
    const bool exact_resident = route_path == BottomPath::kExactResident ||
        route_path == BottomPath::kExactResidentAliases;
    uint32_t regeneration_keff = 0;
    if (exact_resident) {
        for (const auto& level : levels)
            regeneration_keff = std::max<uint32_t>(regeneration_keff,
                level.bitSpacePower + level.lookaheadBits);
        // Exercise in-place full-hash regeneration even when every resident
        // key is deleted and no output witness can drive buffer draining.
        ++regeneration_keff;
    }
    Bytes alias_key;
    uint32_t old_bottom = 0;
    {
        axiom::TRLMap map(levels, 1, path, false);
        map.SetInsertDeltaCap(0);
        if (route_path == BottomPath::kExactResidentAliases) {
            // Preserve lexicographic placement in the second source run while
            // forcing a deleted key to share the live key's full fingerprint.
            const unsigned known_bits = regeneration_keff;
            Require(known_bits < 25, "collision fixture search bound");
            const Bytes live = Key(17);
            const uint64_t prefix = map.HashOfKey(live.data(), live.size()) >> (64 - known_bits);
            alias_key = Key(18);
            alias_key.resize(10);
            bool found = false;
            for (uint64_t nonce = 1; nonce < (uint64_t{1} << 25); ++nonce) {
                std::memcpy(alias_key.data() + 2, &nonce, sizeof(nonce));
                if ((map.HashOfKey(alias_key.data(), alias_key.size()) >> (64 - known_bits)) == prefix) {
                    found = true;
                    break;
                }
            }
            Require(found, "cannot construct distinct-key fingerprint collision");
        }
        axiom::BucketIdAllocator allocator(path, tiers.back().second, tiers);
        std::error_code error;
        Require(allocator.Load(error) && !error, "fixture allocator");
        auto run = [&](uint32_t tier, unsigned begin, unsigned end, uint64_t sequence,
                       bool deletions) {
            const std::string id = allocator.AllocateBucketInTier(tier, error,
                tier + 1 == tiers.size() ? (recovered_bottom ? 2 : 1) :
                    tier + 2 == tiers.size() ? 2 : tiers[tier].second - tiers[tier].first + 1);
            Require(!id.empty() && !error, "fixture run allocation");
            const uint32_t number = allocator.ParseBucketId(id);
            const bool physical_alias = tier + 1 == tiers.size() &&
                number != tiers.back().first;
            if (!physical_alias) map.NotifyBucketCreated(number);
            axiom::Memtable table(4u << 20);
            std::vector<uint64_t> alias_hashes;
            const uint64_t first = sequence;
            const Bytes range_begin = Key(begin), range_end = Key(end);
            if (range_deletions && deletions) {
                const auto prepared = table.PrepareRangeTombstones({{
                    axiom::Slice(range_begin.data(), range_begin.size()),
                    axiom::Slice(range_end.data(), range_end.size()), sequence++}});
                Require(prepared.ok(), "fixture range marker");
            }
            for (unsigned n = begin; n < end; ++n) {
                if (range_deletions && deletions && !(keep_live && n == 17)) continue;
                const Bytes key = n == 18 && !alias_key.empty() ? alias_key : Key(n);
                const bool deleted = deletions && !(keep_live && n == 17);
                const Bytes value(deleted || (deletions && n == 17) ? 0 : 23, 42);
                Require(table.Put(key.data(), key.size(), value.data(), value.size(), sequence++,
                    deleted ? axiom::RecordType::kDelete : axiom::RecordType::kPut) ==
                    axiom::Memtable::PutResult::kInserted, "fixture record");
                if (physical_alias) alias_hashes.push_back(map.HashOfKey(key.data(), key.size()));
            }
            const auto flushed = axiom::FlushMemtables({&table}, id, path, 16, 1, 3,
                physical_alias ? nullptr : &map,
                error, nullptr, false, 0, axiom::kTypedRecordFormat);
            Require(flushed.has_value() && !error, "fixture typed flush");
            if (physical_alias) {
                Require(flushed->sstable_ids.size() == 1 && flushed->sstable_ids.front() == 0,
                        "recovery fixture prefix must fit one SST");
                const std::string segment = id + "-0000";
                map.PutHashBatch(alias_hashes.data(), alias_hashes.size(),
                                 static_cast<uint16_t>(tiers.back().first), segment);
                Require(axiom::WriteSstableTrlSegment(&map, path, segment, 3, error) && !error,
                        "recovery fixture witness");
            }
            Require(allocator.RegisterCompactedRun(number, first, sequence - 1, error) && !error,
                    "fixture registration");
            return number;
        };
        old_bottom = run(tiers.size() - 1, 0, deleted_keys, 1, false);
        if (recovered_bottom) {
            // A durable output prefix can coexist with its original bottom
            // input after interrupted compaction. Overlap deliberately gives
            // the same keys two physical contributors to retire. Opening this
            // image selects complete-output exact retirement, even when the
            // ordinary one-input path uses streaming or epoch publication.
            const uint32_t prefix = run(tiers.size() - 1, 0, 16, 50, false);
            axiom::BucketMetadata partial;
            Require(!partial.load_from_disk(path,
                        axiom::BucketIdAllocator::BucketIdToString(prefix)),
                    "recovery prefix metadata");
            const Bytes first_key = Key(0), last_key = Key(15);
            partial.published_key_ranges.push_back({
                axiom::BucketMetadataBytes(first_key.begin(), first_key.end()),
                axiom::BucketMetadataBytes(last_key.begin(), last_key.end())});
            Require(!partial.save_runmeta_atomic(path), "persist recovery prefix range");
            Require(allocator.GetCompleteRunsInTier(tiers.size() - 1).size() == 2,
                    "recovery fixture needs two physical bottom inputs");
        }
        // Required compaction is demand driven: fill the feeder with newer,
        // unrelated keys. In the partial-coverage case its first run instead
        // carries old versions of the deleted keys that must stay suppressed.
        for (unsigned n = 0; n < 4; ++n) {
            if (outside_older && n == 0) run(1, 0, 32, 50, false);
            else run(1, feeder_key + n, feeder_key + n + 1, feeder_sequence + n, false);
        }
        run(tiers.size() - 2, 0, deleted_keys / 2, deletion_sequence, true);
        run(tiers.size() - 2, deleted_keys / 2, deleted_keys,
            deletion_sequence + deleted_keys / 2 + 4, true);
        if (exact_resident) {
            // Legacy direct callers omit the fragment-publication callbacks,
            // selecting exact retirement while retaining resident-route reuse.
            // No Database or readers are live during this direct merge.
            const size_t bottom_tier = tiers.size() - 1;
            const auto level_for = [&](size_t tier) {
                for (size_t i = 0; i < levels.size(); ++i)
                    if (levels[i].valueMin == tiers[tier].first) return static_cast<int>(i);
                throw std::runtime_error("fixture routing level missing");
            };
            std::vector<std::string> inputs;
            for (size_t tier : {bottom_tier - 1, bottom_tier})
                for (const auto& input : allocator.GetCompleteRunsInTier(tier))
                    inputs.push_back(axiom::BucketIdAllocator::BucketIdToString(input.id));
            const auto compacted = axiom::CompactRuns(path, inputs, &allocator,
                16, 1, 3, false, &map, error,
                static_cast<int>(bottom_tier), 3, nullptr,
                level_for(bottom_tier - 1), level_for(bottom_tier), nullptr, 4, nullptr,
                static_cast<uint16_t>(tiers.back().first), static_cast<uint16_t>(old_bottom),
                nullptr, nullptr, regeneration_keff, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                nullptr, nullptr, nullptr, nullptr, nullptr, false, nullptr, false,
                outside_older ? 50 : feeder_sequence);
            Require(compacted.has_value() && !error, "exact resident compaction failed");
            Require(!map.ValueWidthRefreshActive(static_cast<uint16_t>(tiers.back().first)),
                    "exact resident width refresh did not finish");
        }
    }
    if (crash_after_output) {
        // Fork with no Database, worker or TRLMap alive. Crash after the empty
        // replacement commits but before routes or input files retire. Reopen
        // must use the exact binding to finish deletion, including sidecars.
        const pid_t child = ::fork();
        Require(child >= 0, "cannot fork range recovery fixture");
        if (child == 0) {
            setenv("AXIOM_RANGE_DELETE_CRASH_AFTER_REGISTRATION", "1", 1);
            axiom::Database db(config);
            std::this_thread::sleep_for(std::chrono::seconds(20));
            ::_exit(3);
        }
        int status = 0;
        while (::waitpid(child, &status, 0) < 0) {
            if (errno != EINTR) throw std::runtime_error("wait for range crash fixture failed");
        }
        Require(WIFEXITED(status) && WEXITSTATUS(status) == 88,
                "whole-run deletion missed committed-output crash boundary");
    }
    Model expected;
    if (keep_live) expected[Key(17)] = {};
    for (unsigned n = outside_older ? 1 : 0; n < 4; ++n)
        expected[Key(feeder_key + n)] = Bytes(23, 42);
    const auto check_alias = [&](axiom::Database& db) {
        if (alias_key.empty()) return;
        Bytes value;
        std::error_code error;
        Require(!db.Get(alias_key.data(), alias_key.size(), value, error) && !error,
                "deleted fingerprint alias became visible");
    };
    {
        axiom::Database db(config);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!Peer::BottomReplaced(db, old_bottom) && std::chrono::steady_clock::now() < deadline) {
            Check(db, expected, 32);
            check_alias(db);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Require(Peer::BottomReplaced(db, old_bottom), "bottom compaction did not finish");
        Check(db, expected, 32);
        check_alias(db);
        db.Shutdown();
        const auto bottom = Peer::Bottom(db);
        Require(bottom != nullptr, "bottom metadata missing");
        std::vector<std::string> paths;
        for (uint64_t id : bottom->sstable_ids) {
            paths.push_back(axiom::SstablePath(path, bottom->bucket_id, id, bottom->file_number));
        }
        axiom::SortedRunReader reader;
        Require(reader.Open(paths, path + "/" + bottom->bucket_id + ".vpmeta", false,
                0, false, nullptr, 0, nullptr, bottom->record_format, bottom->record_base_seq),
                "physical bottom reader");
        Bytes key, value;
        size_t live = 0, tombstones = 0;
        while (reader.Next(key, value)) {
            if (axiom::IsDeletion(reader.LastType())) ++tombstones;
            else { ++live; Require(keep_live && key == Key(17) && value.empty(), "unexpected bottom key"); }
        }
        Require(!reader.Status() && live == static_cast<size_t>(keep_live), "physical live count");
        Require(tombstones == (!range_deletions && outside_older
                    ? 32u - static_cast<unsigned>(keep_live) : 0u),
                "bottom reclamation/coverage invariant");
        if (range_deletions)
            Require(static_cast<bool>(bottom->range_tombstones) == outside_older,
                    "bottom range marker reclamation/coverage invariant");
        if (!outside_older)
            Require(Peer::Routes(db) == expected.size(), "deleted physical routes retained");
        if (range_deletions && deleted_keys > 32) {
            const auto after = axiom::GetRangeDeletionStats();
            Require(after.whole_run_jobs > range_before.whole_run_jobs &&
                    after.routes_retired - range_before.routes_retired >= deleted_keys &&
                    after.merge_pages_skipped - range_before.merge_pages_skipped > 16 &&
                    after.boundary_records_read - range_before.boundary_records_read < deleted_keys / 4,
                    "whole-run deletion scanned the interior or missed route retirement");
        }
    }
    {
        axiom::Database db(config);
        Check(db, expected, 32);
        check_alias(db);
        Require(Peer::Authoritative(db), "routing replay incomplete after bottom reclamation");
        if (!outside_older)
            Require(Peer::Routes(db) == expected.size(), "deleted witness replayed");
        const Bytes key = Key(0);
        Require(!db.Put(key.data(), key.size(), nullptr, 0), "reinsert empty key after reclamation");
        expected[key] = {};
        db.ForceFlush();
        if (!keep_live && !outside_older) {
            const auto empty_bottom = Peer::Bottom(db);
            Require(empty_bottom && empty_bottom->chunks.empty(),
                    "empty bottom disappeared before reuse");
            const uint64_t empty_sequence = empty_bottom->record_max_seq;
            // Drive demand through the normal scheduler until the physically
            // empty resident is itself consumed. A tombstone-only final merge
            // must leave a legal input for the next generation.
            for (unsigned generation = 0; generation < 512 &&
                 !Peer::BottomAdvanced(db, empty_sequence); ++generation) {
                const Bytes next_key = Key(40);
                const Bytes next_value{static_cast<uint8_t>(generation)};
                Require(!db.Put(next_key.data(), next_key.size(),
                                next_value.data(), next_value.size()),
                        "write after complete bottom deletion");
                expected[next_key] = next_value;
                db.ForceFlush();
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (!Peer::BottomAdvanced(db, empty_sequence) &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Require(Peer::BottomAdvanced(db, empty_sequence), "empty bottom was never compacted again");
            Check(db, expected, 100);
        }
    }
    { axiom::Database db(config); Check(db, expected, 32); check_alias(db); }
}
}  // namespace

int main(int argc, char** argv) {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-delete-" + std::to_string(getpid()));
    try {
        std::filesystem::create_directories(root);
        const bool ranges = argc == 2 && std::string(argv[1]) == "--ranges";
        Require(argc == 1 || ranges, "unknown test argument");
        if (!ranges) {
            Codec();
            WriteOrdering();
            DelayedWriter((root / "delayed-writer").string());
            Exercise((root / "unaligned").string(), false, false);
            Exercise((root / "aligned-wal").string(), true, true);
        }
        const auto exercise_bottom = [&](const std::string& name, bool live, bool outside,
                                         BottomPath path = BottomPath::kDefault) {
            BottomReclamation((root / name).string(), live, outside, path, ranges);
        };
        for (bool streaming : {false, true}) {
            setenv("AXIOM_ROUTE_STREAMING", streaming ? "1" : "0", 1);
            const std::string mode = streaming ? "stream" : "epoch";
            exercise_bottom(mode + "-empty", false, false);
            exercise_bottom(mode + "-live", true, false);
            exercise_bottom(mode + "-outside", true, true);
            exercise_bottom(mode + "-recovered-empty", false, false, BottomPath::kRecovery);
            exercise_bottom(mode + "-recovered-live", true, false, BottomPath::kRecovery);
            exercise_bottom(mode + "-recovered-outside", true, true, BottomPath::kRecovery);
        }
        exercise_bottom("exact-resident-empty", false, false, BottomPath::kExactResident);
        exercise_bottom("exact-resident-live", true, false, BottomPath::kExactResident);
        exercise_bottom("exact-resident-outside", true, true, BottomPath::kExactResident);
        exercise_bottom("exact-resident-aliases", true, false, BottomPath::kExactResidentAliases);
        if (ranges)
            BottomReclamation((root / "whole-run-large").string(), false, false,
                              BottomPath::kDefault, true, 8192);
        if (ranges)
            BottomReclamation((root / "whole-run-crash").string(), false, false,
                              BottomPath::kDefault, true, 32, true);
        std::cout << "PASS " << (ranges ? "range" : "point")
                  << " tombstone compaction, reclamation, routes and reopen\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << " evidence=" << root << '\n';
        return 1;
    }
}
