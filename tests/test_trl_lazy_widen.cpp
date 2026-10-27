#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

bool HasValue(const std::vector<uint16_t>& candidates, uint16_t value) {
    return std::find(candidates.begin(), candidates.end(), value) !=
           candidates.end();
}

uint64_t FirstPopulationRequiringQuotient(unsigned target_bsp) {
    // Select data that actually opens the requested capacity migration. The
    // successor geometry and parent-domain assertions remain fixed below;
    // test_trl_memory_geometry independently checks the sizing coefficient.
    const uint64_t smaller_capacity = static_cast<uint64_t>(
        static_cast<double>(uint64_t{1} << (target_bsp - 1u)) *
        axiom::TRLMap::kMemoryOptimalMaxFill);
    return smaller_capacity + 1u;
}

axiom::TRLMap::LevelConfig FusedSplitConfig(bool append = false,
                                           unsigned promoted_bits = 1) {
    axiom::TRLMap::LevelConfig cfg;
    // Derive an exact one-bit active-incoming transition, independent of the
    // allocator's segment geometry. The append epoch uses its capacity rule.
    cfg.bitSpacePower = append ? 14 :
        axiom::TRLMap::MemoryOptimalBitSpacePower(4096, 24) - promoted_bits;
    cfg.lookaheadBits = 24 - cfg.bitSpacePower;
    cfg.valueBits = append ? 0 : 2;
    cfg.valueMin = 0;
    cfg.valueMax = append ? 0 : 3;
    return cfg;
}

uint64_t SplitHash(const axiom::TRLMap::LevelConfig& cfg, uint64_t slot,
                   unsigned prefix, uint64_t suffix) {
    const unsigned remainder = 63 - cfg.bitSpacePower;
    return (slot << (64 - cfg.bitSpacePower)) |
        (uint64_t{prefix} << remainder) |
        (suffix & ((uint64_t{1} << remainder) - 1));
}

bool PrepareSplit(axiom::TRLMap& map,
                  const axiom::TRLMap::LevelConfig& cfg,
                  bool append, unsigned promoted_bits, uint64_t* token) {
    *token = 0;
    const bool ready = append
        ? map.EnsureLevelCapacityForRegeneration(
              0, uint64_t{3} << (cfg.bitSpacePower + promoted_bits - 2), 24)
        : map.PrepareLevelForActiveIncoming(0, 4096, 24, token) ==
              axiom::TRLMap::RegenerationCapacityResult::kReady;
    if (!ready || !map.GetMemoryBreakdown().migrating ||
        map.GetLevelLayout()[0].cfg.bitSpacePower !=
            cfg.bitSpacePower + promoted_bits) {
        std::cerr << "fused split fixture did not establish requested geometry\n";
        return false;
    }
    return true;
}

bool SettleSplit(axiom::TRLMap& map, uint64_t token) {
    // Do not clear an append width epoch: old witnesses intentionally retain
    // their old width, and the byte oracle must observe that exact encoding.
    return (token == 0 || map.ReleaseActiveIncomingMigration(0, token)) &&
        map.SettleReleasedMigrationForSource(0) &&
        !map.GetMemoryBreakdown().migrating;
}

bool SamePackedChunks(axiom::TRLMap& a, axiom::TRLMap& b) {
    const auto layout = a.GetLevelLayout();
    const auto other = b.GetLevelLayout();
    if (layout.size() != other.size()) return false;
    for (size_t level = 0; level < layout.size(); ++level) {
        if (layout[level].chunkCount != other[level].chunkCount ||
            layout[level].bitsPerEntry != other[level].bitsPerEntry)
            return false;
        for (uint64_t local = 0; local < layout[level].chunkCount; ++local) {
            const uint64_t chunk = layout[level].baseChunk + local;
            std::vector<uint8_t> left(a.GetSerializedChunkSize(chunk));
            std::vector<uint8_t> right(b.GetSerializedChunkSize(chunk));
            if (left.size() != right.size() ||
                a.SerializeChunk(chunk, left.data(), left.size()) != left.size() ||
                b.SerializeChunk(chunk, right.data(), right.size()) != right.size() ||
                left != right) {
                std::cerr << "fused/reference packed bytes differ chunk=" << chunk << '\n';
                return false;
            }
        }
    }
    return true;
}

// Independent byte oracle: do not call either the production split/order
// helper or its packed field helpers. Decode the pre-migration serialized
// parent bit by bit, preserve resident order while grouping successor slots,
// and independently synthesize the complete child checkpoint bytes.
uint64_t OracleBits(const uint8_t* bytes, size_t offset, unsigned width) {
    uint64_t value = 0;
    for (unsigned bit = 0; bit < width; ++bit)
        value |= uint64_t{(bytes[(offset + bit) / 8u] >> ((offset + bit) % 8u)) & 1u} << bit;
    return value;
}
void OracleStore(uint8_t* bytes, size_t offset, uint64_t value, unsigned width) {
    for (unsigned bit = 0; bit < width; ++bit) {
        const uint8_t mask = static_cast<uint8_t>(1u << ((offset + bit) % 8u));
        bytes[(offset + bit) / 8u] = static_cast<uint8_t>(
            (bytes[(offset + bit) / 8u] & ~mask) |
            (((value >> bit) & 1u) != 0 ? mask : 0));
    }
}
struct SplitByteOracle {
    axiom::TRLMap::LevelLayout old;
    std::vector<std::vector<uint8_t>> chunks;
    std::vector<uint8_t> widths;
    explicit SplitByteOracle(axiom::TRLMap& map) : old(map.GetLevelLayout()[0]) {
        for (uint32_t value = old.cfg.valueMin; value <= old.cfg.valueMax; ++value)
            widths.push_back(map.GetValueWidth(static_cast<uint16_t>(value)));
        for (uint64_t local = 0; local < old.chunkCount; ++local) {
            const uint64_t chunk = old.baseChunk + local;
            chunks.emplace_back(map.GetSerializedChunkSize(chunk));
            if (!chunks.back().empty() && map.SerializeChunk(
                    chunk, chunks.back().data(), chunks.back().size()) != chunks.back().size())
                throw std::runtime_error("oracle could not capture packed parent");
        }
    }
    bool Check(axiom::TRLMap& map, const std::vector<uint64_t>& incoming = {},
               const std::vector<uint8_t>& actions = {}, uint16_t output_value = 0,
               bool append = false) const {
        constexpr size_t header = 13;
        constexpr size_t bitmap_bytes = 128;
        const auto now = map.GetLevelLayout()[0];
        const unsigned promoted = now.cfg.bitSpacePower - old.cfg.bitSpacePower;
        struct Entry { uint64_t la; uint64_t value; };
        std::map<uint64_t, std::vector<Entry>> slots;
        for (size_t local = 0; local < chunks.size(); ++local) {
            const auto& bytes = chunks[local];
            if (bytes.empty()) continue;
            const uint32_t count = static_cast<uint32_t>(OracleBits(bytes.data(), 9u * 8u, 32));
            const uint8_t* packed = bytes.data() + header + bitmap_bytes;
            uint32_t read = 0;
            for (uint64_t slot = 0; slot < 1024; ++slot) {
                if (OracleBits(bytes.data() + header, slot, 1) == 0) continue;
                bool ended = false;
                while (!ended && read < count) {
                    const size_t bit = static_cast<size_t>(read++) * old.bitsPerEntry;
                    ended = OracleBits(packed, bit, 1) != 0;
                    const uint64_t la = OracleBits(packed, bit + 1u, old.cfg.lookaheadBits);
                    const uint64_t value = OracleBits(
                        packed, bit + 1u + old.cfg.lookaheadBits, old.cfg.valueBits);
                    const unsigned kept_width = widths.at(value) - promoted;
                    const uint64_t prefix = (la >> kept_width) & ((uint64_t{1} << promoted) - 1u);
                    const uint64_t successor = ((local * 1024u + slot) << promoted) | prefix;
                    slots[successor].push_back({la & ((uint64_t{1} << kept_width) - 1u), value});
                }
                if (!ended) return false;
            }
            if (read != count) return false;
        }
        const unsigned incoming_width = incoming.empty() ? 0 :
            std::min<unsigned>(map.GetValueWidth(output_value), now.cfg.lookaheadBits);
        for (size_t i = 0; i < incoming.size(); ++i) {
            if (!actions.empty() && actions[i] != 0) continue;
            const uint64_t slot = incoming[i] >> (64u - now.cfg.bitSpacePower);
            const uint64_t full_la = now.cfg.lookaheadBits == 0 ? 0 :
                (incoming[i] >> (64u - now.cfg.bitSpacePower - now.cfg.lookaheadBits)) &
                    ((uint64_t{1} << now.cfg.lookaheadBits) - 1u);
            const Entry entry{full_la >> (now.cfg.lookaheadBits - incoming_width),
                              static_cast<uint64_t>(output_value - now.cfg.valueMin)};
            auto& run = slots[slot];
            if (append) run.push_back(entry);
            else run.insert(run.begin(), entry);
        }
        for (uint64_t local = 0; local < now.chunkCount; ++local) {
            const auto first = slots.lower_bound(local * 1024u);
            const auto last = slots.lower_bound((local + 1u) * 1024u);
            size_t entries = 0;
            for (auto at = first; at != last; ++at) entries += at->second.size();
            const uint64_t chunk = now.baseChunk + local;
            std::vector<uint8_t> actual(map.GetSerializedChunkSize(chunk));
            if (actual.empty()) {
                if (entries != 0) return false;
                continue;
            }
            if (map.SerializeChunk(chunk, actual.data(), actual.size()) != actual.size()) return false;
            const size_t payload_bytes = (((entries + 3u) & ~size_t{3}) * now.bitsPerEntry + 7u) / 8u;
            std::vector<uint8_t> expected(header + bitmap_bytes + payload_bytes, 0);
            OracleStore(expected.data(), 0, chunk, 64);
            OracleStore(expected.data(), 64, now.bitsPerEntry, 8);
            OracleStore(expected.data(), 72, entries, 32);
            size_t written = 0;
            for (auto at = first; at != last; ++at) {
                OracleStore(expected.data() + header, at->first % 1024u, 1, 1);
                for (size_t i = 0; i < at->second.size(); ++i) {
                    const Entry& entry = at->second[i];
                    const size_t bit = written++ * now.bitsPerEntry;
                    auto* packed = expected.data() + header + bitmap_bytes;
                    OracleStore(packed, bit, i + 1u == at->second.size(), 1);
                    OracleStore(packed, bit + 1u, entry.la, now.cfg.lookaheadBits);
                    OracleStore(packed, bit + 1u + now.cfg.lookaheadBits,
                                entry.value, now.cfg.valueBits);
                }
            }
            if (actual != expected) {
                std::cerr << "independent split byte oracle differs old-bpe=" << old.bitsPerEntry
                          << " promoted=" << promoted << " chunk=" << chunk << '\n';
                return false;
            }
        }
        return true;
    }
};

bool CheckFusedSplitReference(bool append, bool sparse,
                             bool selected_stream, unsigned promoted_bits) {
    const auto cfg = FusedSplitConfig(append, promoted_bits);
    axiom::TRLMap fused(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    axiom::TRLMap reference(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    std::array<std::vector<uint64_t>, 2> residents;
    std::vector<uint64_t> incoming;
    std::mt19937_64 rng(0x465553454453504cULL);
    // Prefix collisions, a prefix-1-only old run, and both sides of 511/512.
    // Separate physical values use different widths in the same parent run.
    for (uint64_t slot : {0u, 1u, 17u, 511u, 512u, 700u, 1023u}) {
        if (sparse && slot >= 512) continue;
        for (unsigned i = 0; i < 41; ++i) {
            const uint64_t hash = SplitHash(cfg, slot, slot == 17 ? 1 : i % 2, rng());
            auto& values = residents[append ? 0 : i % 2];
            values.push_back(hash);
            if (i % 11 == 0) values.push_back(hash);
        }
    }
    for (uint64_t slot : {0u, 1u, 2u, 17u, 18u, 510u, 511u, 512u, 700u, 1023u}) {
        for (unsigned i = 0; i < 13; ++i) {
            const uint64_t hash = SplitHash(cfg, slot, i % 2, rng());
            incoming.push_back(hash);
            if (i % 5 == 0) incoming.push_back(hash);
        }
    }
    std::sort(incoming.begin(), incoming.end());
    for (axiom::TRLMap* map : {&fused, &reference}) {
        map->SetInsertDeltaCap(0);
        if (!append) map->NotifyBucketCreatedCapped(
            1, cfg.bitSpacePower + std::min<unsigned>(3, cfg.lookaheadBits));
        for (size_t value = 0; value < residents.size(); ++value) {
            auto batch = residents[value];
            if (!batch.empty()) map->PutHashBatch(
                batch.data(), batch.size(), static_cast<uint16_t>(value), std::string());
        }
    }
    const SplitByteOracle oracle(fused);
    uint64_t fused_token = 0, reference_token = 0;
    if (!PrepareSplit(fused, cfg, append, promoted_bits, &fused_token) ||
        !PrepareSplit(reference, cfg, append, promoted_bits, &reference_token))
        return false;
    std::vector<uint8_t> actions(incoming.size(), 0);
    if (selected_stream)
        for (size_t i = 0; i < actions.size(); ++i) actions[i] = i % 3 == 1;
    const size_t selected = std::count(actions.begin(), actions.end(), uint8_t{0});
    const uint16_t output_value = append ? 0 : 3;
    axiom::TRLMap::PublishedChunkLockStats stats, reference_stats;
    const uint64_t admitted_overlap = fused.PublishedRelocationMapTransientUpperBound(
        0, 0, output_value, {});
    {
        auto freeze = fused.AcquireSweepWidthFreeze();
        fused.PutPublishedHashBatchWidthFrozen(incoming.data(),
            selected_stream ? actions.data() : nullptr, incoming.size(), selected,
            output_value, append, &stats);
    }
    {
        auto freeze = reference.AcquireSweepWidthFreeze();
        reference.PutPublishedHashBatchWidthFrozen(incoming.data(),
            selected_stream ? actions.data() : nullptr, incoming.size(), selected,
            output_value, append, &reference_stats, false);
    }
    const bool expected_fused = !sparse && !selected_stream && promoted_bits == 1;
    const uint64_t resident_count = residents[0].size() + residents[1].size();
    if (stats.split_fused_parents != static_cast<uint64_t>(expected_fused) ||
        reference_stats.split_fused_parents != 0 ||
        (expected_fused &&
            (stats.split_fused_newcomers != selected ||
             stats.split_fused_resident_entries != resident_count ||
             stats.split_fused_peak_bytes == 0 ||
             stats.split_fused_peak_bytes > stats.split_fused_limit_bytes ||
             stats.split_fused_limit_bytes > admitted_overlap +
                 selected * fused.GetLevelLayout()[0].bitsPerEntry / 8u))) {
        std::cerr << "fused split path/accounting/bound mismatch append=" << append
                  << " sparse=" << sparse << " selected=" << selected_stream
                  << " bits=" << promoted_bits << '\n';
        return false;
    }
    // Both new and old witnesses must be usable before migration completion.
    for (size_t value = 0; value < residents.size(); ++value)
        for (uint64_t hash : residents[value])
            if (!HasValue(fused.GetByHash(hash), value)) return false;
    for (size_t i = 0; i < incoming.size(); ++i)
        if (actions[i] == 0 && !HasValue(fused.GetByHash(incoming[i]), output_value))
            return false;
    {
        auto freeze = fused.AcquireSweepWidthFreeze();
        const std::vector<uint16_t> values = append
            ? std::vector<uint16_t>{0} : std::vector<uint16_t>{0, 1, 3};
        if (fused.CountPackedEntriesForValuesWidthFrozen(values) !=
            resident_count + selected) return false;
    }
    return SettleSplit(fused, fused_token) && SettleSplit(reference, reference_token) &&
        SamePackedChunks(fused, reference) &&
        oracle.Check(fused, incoming, actions, output_value, append);
}

bool CheckPackedSplitWidths(unsigned bpe, bool upper_empty) {
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = 10;
    cfg.lookaheadBits = bpe - 1u;
    cfg.valueBits = 0;
    cfg.valueMin = cfg.valueMax = 11;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);
    std::vector<uint64_t> hashes;
    std::mt19937_64 random(UINT64_C(0x5041434b45445255) + bpe);
    for (uint64_t slot : {0u, 1u, 3u, 17u, 511u, 512u, 700u, 1023u}) {
        if (upper_empty && slot >= 512) continue;
        // Include long mixed runs, singleton runs, zero-only/one-only prefix
        // subruns, duplicate hashes and exact packed byte/word boundaries.
        const size_t count = slot == 1 ? 1 : slot == 3 ? 4097 : 37;
        for (size_t i = 0; i < count; ++i) {
            const unsigned prefix = slot == 17 ? 1 : slot == 700 ? 0 : i % 2u;
            const uint64_t hash = SplitHash(cfg, slot, prefix, random());
            hashes.push_back(hash);
            if (i % 11u == 0) hashes.push_back(hash);
        }
    }
    map.PutHashBatch(hashes.data(), hashes.size(), 11, std::string());
    const SplitByteOracle oracle(map);
    if (!map.EnsureLevelCapacityForRegeneration(0, 1536,
                                                cfg.bitSpacePower + cfg.lookaheadBits) ||
        map.GetLevelLayout()[0].cfg.bitSpacePower != 11 ||
        !map.GetMemoryBreakdown().migrating || !SettleSplit(map, 0)) return false;
    if (!oracle.Check(map)) return false;
    for (uint64_t hash : hashes)
        if (!HasValue(map.GetByHash(hash), 11)) return false;
    return true;
}

bool CheckFusedSplitConcurrent() {
    const auto cfg = FusedSplitConfig();
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    axiom::TRLMap reference(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    std::array<std::vector<uint64_t>, 2> incoming;
    std::vector<uint64_t> residents;
    std::mt19937_64 rng(0x504152454e54464cULL);
    for (uint64_t slot = 0; slot < 1024; ++slot) {
        residents.push_back(SplitHash(cfg, slot, slot % 2, rng()));
        incoming[slot / 512].push_back(SplitHash(cfg, slot, (slot + 1) % 2, rng()));
    }
    for (auto& batch : incoming) std::sort(batch.begin(), batch.end());
    for (auto* target : {&map, &reference}) {
        target->SetInsertDeltaCap(0);
        auto batch = residents;
        target->PutHashBatch(batch.data(), batch.size(), 0, std::string());
    }
    uint64_t token = 0, reference_token = 0;
    if (!PrepareSplit(map, cfg, false, 1, &token) ||
        !PrepareSplit(reference, cfg, false, 1, &reference_token)) return false;
    std::atomic<bool> start{false}, stop{false};
    std::atomic<uint64_t> misses{0}, checks{0};
    std::array<axiom::TRLMap::PublishedChunkLockStats, 2> stats;
    std::thread reader([&] {
        size_t i = 0;
        while (!stop.load(std::memory_order_acquire)) {
            if (!HasValue(map.GetByHash(residents[i++ % residents.size()]), 0))
                misses.fetch_add(1, std::memory_order_relaxed);
            checks.fetch_add(1, std::memory_order_relaxed);
        }
    });
    std::array<std::thread, 2> workers;
    for (size_t lane = 0; lane < workers.size(); ++lane) {
        workers[lane] = std::thread([&, lane] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            auto freeze = map.AcquireSweepWidthFreeze();
            const auto& batch = incoming[lane];
            map.PutPublishedHashBatchWidthFrozen(batch.data(), nullptr,
                batch.size(), batch.size(), 3, false, &stats[lane]);
        });
    }
    while (checks.load(std::memory_order_relaxed) < 16) std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();
    stop.store(true, std::memory_order_release);
    reader.join();
    // Each lane owns one successor child, but exactly one owns the old parent.
    // The loser must still insert its entire batch after observing the flip.
    if (misses.load() != 0 || stats[0].split_fused_parents +
            stats[1].split_fused_parents != 1 ||
        stats[0].split_fused_newcomers + stats[1].split_fused_newcomers != 512)
        return false;
    for (const auto& batch : incoming) {
        auto freeze = reference.AcquireSweepWidthFreeze();
        reference.PutPublishedHashBatchWidthFrozen(batch.data(), nullptr,
            batch.size(), batch.size(), 3, false, nullptr, false);
    }
    return SettleSplit(map, token) && SettleSplit(reference, reference_token) &&
        SamePackedChunks(map, reference);
}

bool CheckFusedSplitSourceAliases() {
    auto cfg = FusedSplitConfig();
    cfg.valueBits = 7;
    cfg.valueMax = 127;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);
    const uint64_t fast = SplitHash(cfg, 17, 1, 17);
    const uint64_t slow = fast + 1;  // same complete source predicate
    const uint64_t sibling = SplitHash(cfg, 700, 0, 91);
    for (uint16_t value : {0, 64}) {
        std::array<uint64_t, 2> hashes{fast, slow};
        map.PutHashBatch(hashes.data(), hashes.size(), value, std::string());
    }
    uint64_t sibling_copy = sibling;
    map.PutHashBatch(&sibling_copy, 1, 66, std::string());
    std::vector<uint16_t> inputs(65);
    for (size_t i = 0; i < inputs.size(); ++i) inputs[i] = i;
    uint64_t token = 0;
    if (!PrepareSplit(map, cfg, false, 1, &token)) return false;
    for (uint64_t hash : {fast, slow}) {
        std::array<uint8_t, 9> masks{};
        masks[0] = masks[8] = 1;
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            &hash, masks.data(), 1, masks.size(), 65, inputs, -1, true);
        if (stats.source_routes != 2 || stats.inserted_routes != 1 ||
            stats.removed_routes != 2 || stats.reused_routes != 0 ||
            stats.insert_locks.split_fused_parents != (hash == fast ? 1u : 0u))
            return false;
        if (map.CountPackedEntriesForValuesWidthFrozen({0, 64}) !=
                (hash == fast ? 2u : 0u) ||
            map.CountPackedEntriesForValuesWidthFrozen({65}) !=
                (hash == fast ? 1u : 2u)) return false;
        if (hash == fast && (!HasValue(map.GetByHash(slow), 0) ||
                            !HasValue(map.GetByHash(slow), 64))) return false;
    }
    return HasValue(map.GetByHash(fast), 65) &&
        HasValue(map.GetByHash(slow), 65) && HasValue(map.GetByHash(sibling), 66) &&
        SettleSplit(map, token);
}

bool CheckSparseWiden(unsigned promoted_bits) {
    constexpr uint16_t value = 11;
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = 10;
    cfg.lookaheadBits = 14;
    cfg.valueBits = 0;
    cfg.valueMin = cfg.valueMax = value;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);

    // Sparse, nonempty children on both sides of old-slot boundaries, long
    // same-slot runs, and repeated witnesses. For 11/12-bit jumps, prefixes
    // from a SINGLE old slot must populate multiple successor children; for
    // <=10 bits, child identity depends on the old slot alone.
    std::vector<uint64_t> hashes;
    for (uint64_t slot : {0u, 1u, 255u, 256u, 511u, 512u, 1022u, 1023u}) {
        for (uint64_t i = 0; i < 37; ++i) {
            const uint64_t prefix = (i * 4711u) & ((uint64_t{1} << 14) - 1u);
            const uint64_t hash = (slot << 54) | (prefix << 40) | i;
            hashes.push_back(hash);
            if (i % 7 == 0) hashes.push_back(hash);
        }
    }
    map.PutHashBatch(hashes.data(), hashes.size(), value, std::string());
    const uint64_t projected = uint64_t{3} << (8u + promoted_bits);
    if (!map.EnsureLevelCapacityForRegeneration(0, projected, 24)) {
        std::cerr << "sparse widen preparation failed bits=" << promoted_bits << '\n';
        return false;
    }
    const auto pending = map.GetLevelLayout();
    if (pending.size() != 1 || pending[0].cfg.bitSpacePower != 10 + promoted_bits ||
        pending[0].cfg.lookaheadBits != 14 - promoted_bits ||
        !map.GetMemoryBreakdown().migrating) {
        std::cerr << "sparse widen geometry mismatch bits=" << promoted_bits << '\n';
        return false;
    }

    // Cold-parent completion uses the split kernel without a subsequent
    // refresh mutation that could mask a split-only order or count error.
    map.FinishValueWidthRefresh(value);
    if (map.GetMemoryBreakdown().migrating) {
        std::cerr << "sparse widen did not settle bits=" << promoted_bits << '\n';
        return false;
    }
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.CountPackedEntriesForValuesWidthFrozen({value}) != hashes.size()) {
            std::cerr << "sparse widen changed multiplicity bits=" << promoted_bits << '\n';
            return false;
        }
    }
    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), value)) {
            std::cerr << "sparse widen lost route bits=" << promoted_bits << '\n';
            return false;
        }
    }
    return true;
}

// Reproduce the scheduler/worker interleaving from the 5B load: the bottom
// preflight establishes its full-hash epoch, background workers finish the
// physical split, and a disjoint upper merge acquires the migration namespace
// before CompactRuns validates the already-prepared bottom a second time.
bool CheckPreparedBottomDuringUnrelatedMigration(bool recovered_debt,
                                                bool finish_before_foreign) {
    using Result = axiom::TRLMap::RegenerationCapacityResult;
    constexpr uint16_t bottom_value = 0;
    constexpr uint32_t target_k = 24;
    axiom::TRLMap::LevelConfig bottom;
    bottom.bitSpacePower = 14;
    bottom.lookaheadBits = recovered_debt ? 10 : 5;
    bottom.valueBits = 0;
    bottom.valueMin = bottom_value;
    bottom.valueMax = bottom_value;
    auto upper = FusedSplitConfig();
    upper.valueMin = 1;
    upper.valueMax = 4;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!map.AddLevel(upper)) return false;
    map.SetInsertDeltaCap(0);
    if (recovered_debt) {
        // Replay derives the full global field K but restores the narrower
        // known-width ledger BEFORE inserting persisted witnesses. There is
        // no mixed-width epoch until this value is regenerated from full hashes.
        map.NotifyBucketCreatedCapped(bottom_value, 19, false);
    }
    std::mt19937_64 rng(0x505245464c494748ULL);
    std::vector<uint64_t> resident(1000), upper_hashes(100);
    for (auto& hash : resident) hash = rng();
    for (auto& hash : upper_hashes) hash = rng();
    map.PutHashBatch(resident.data(), resident.size(), bottom_value, "");
    map.PutHashBatch(upper_hashes.data(), upper_hashes.size(), upper.valueMin, "");
    uint32_t established = 0;
    if (map.PrepareLevelCapacityForRegeneration(
            0, resident.size(), target_k, &established) != Result::kReady ||
        established != target_k) {
        std::cerr << "bottom preflight did not establish capacity/contract\n";
        return false;
    }
    if (recovered_debt) {
        if (map.GetMemoryBreakdown().migrating ||
            map.ValueWidthRefreshActive(bottom_value) ||
            map.MinLiveKnownBits(0) != 19) {
            std::cerr << "recovered bottom did not retain genuine inactive debt\n";
            return false;
        }
    } else if (!map.GetMemoryBreakdown().migrating ||
               !map.SettleReleasedMigrationForSource(0) ||
               map.GetMemoryBreakdown().migrating ||
               !map.ValueWidthRefreshActive(bottom_value)) {
        std::cerr << "bottom preflight did not retain its prepared refresh epoch\n";
        return false;
    }
    map.MarkMergeTransition({0}, {0});
    uint64_t token = 0;
    if (map.PrepareLevelForActiveIncoming(1, 4096, target_k, &token) !=
            Result::kReady || token == 0 ||
        !map.GetMemoryBreakdown().migrating) {
        std::cerr << "unrelated active-incoming migration was not held\n";
        return false;
    }
    const auto before = map.GetLevelLayout();
    established = 0;
    if (map.PrepareLevelCapacityForRegeneration(
            0, resident.size(), target_k, &established) != Result::kReady ||
        established != target_k) {
        std::cerr << "already-prepared bottom falsely deferred behind unrelated migration\n";
        return false;
    }
    // The held upper migration still excludes a second operation on THAT
    // level. Independent bottom growth is now legal and is covered by the
    // disjoint-level test; do not mutate this refresh fixture's geometry here.
    if (map.PrepareLevelCapacityForRegeneration(
            1, 1, target_k, nullptr) != Result::kDeferred) {
        std::cerr << "same-level migration was incorrectly accepted\n";
        return false;
    }
    map.SetLevelEffectiveK(0, target_k);  // Already-established geometry: no repack.
    if (recovered_debt && !map.BeginValueWidthRefresh(bottom_value)) {
        std::cerr << "recovered bottom refresh falsely refused unrelated migration\n";
        return false;
    }
    if (!map.ValueWidthRefreshActive(bottom_value)) return false;
    const auto during = map.GetLevelLayout();
    if (during[0].cfg.bitSpacePower != before[0].cfg.bitSpacePower ||
        during[0].cfg.lookaheadBits != before[0].cfg.lookaheadBits ||
        during[0].cfg.alt_width != (recovered_debt ? 5 : 4) ||
        map.GetValueWidth(bottom_value) != during[0].cfg.lookaheadBits ||
        during[1].cfg.bitSpacePower != before[1].cfg.bitSpacePower ||
        during[1].cfg.lookaheadBits != before[1].cfg.lookaheadBits ||
        !map.GetMemoryBreakdown().migrating ||
        map.SettleReleasedMigrationForSource(1)) {
        std::cerr << "bottom refresh changed geometry or foreign migration ownership\n";
        return false;
    }
    std::sort(resident.begin(), resident.end());
    const size_t split = resident.size() / 2;
    // The public legacy point refresher and inline fused kernel operate on
    // disjoint halves of the SAME epoch while the foreign migration is held.
    if (!map.RefreshRoutesByHashBatch(resident.data(), split, bottom_value)) {
        std::cerr << "legacy bottom refresh falsely refused unrelated migration\n";
        return false;
    }
    {
        const size_t remaining = resident.size() - split;
        std::vector<uint8_t> provenance(remaining, 1);
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            resident.data() + split, provenance.data(), remaining, 1,
            bottom_value, std::vector<uint16_t>{bottom_value});
        if (stats.source_routes != remaining ||
            stats.reused_routes != remaining ||
            stats.refreshed_routes != remaining ||
            stats.inserted_routes != 0 || stats.removed_routes != 0 ||
            map.CountPackedEntriesForValuesWidthFrozen({bottom_value}) !=
                resident.size() ||
            map.CountPackedEntriesForValuesWidthFrozen({upper.valueMin}) !=
                upper_hashes.size()) {
            std::cerr << "bottom regeneration changed route multiplicity\n";
            return false;
        }
    }
    if (finish_before_foreign) {
        map.FinishValueWidthRefresh(bottom_value);
        if (map.ValueWidthRefreshActive(bottom_value)) return false;
    }
    if (!map.GetMemoryBreakdown().migrating ||
        map.SettleReleasedMigrationForSource(1) ||
        !map.ReleaseActiveIncomingMigration(1, token) ||
        !map.SettleReleasedMigrationForSource(1) ||
        map.GetMemoryBreakdown().migrating) {
        std::cerr << "independent bottom completion disturbed migration ownership\n";
        return false;
    }
    if (!finish_before_foreign) {
        // Foreign promotion must retain the still-live bottom refresh epoch;
        // clearing it afterward must not depend on its now-retired owner.
        if (!map.ValueWidthRefreshActive(bottom_value)) return false;
        map.FinishValueWidthRefresh(bottom_value);
    }
    map.UnmarkMergeTransition({0}, {0});
    const auto after = map.GetLevelLayout();
    if (after[0].cfg.bitSpacePower != before[0].cfg.bitSpacePower ||
        after[0].cfg.lookaheadBits != before[0].cfg.lookaheadBits ||
        after[0].cfg.alt_width_active || map.MinLiveKnownBits(0) != target_k) {
        std::cerr << "unrelated migration completion reverted bottom contract\n";
        return false;
    }
    for (auto hash : resident)
        if (!HasValue(map.GetByHash(hash), bottom_value)) return false;
    for (auto hash : upper_hashes)
        if (!HasValue(map.GetByHash(hash), upper.valueMin)) return false;
    return true;
}

}  // namespace

int main() {
    bool independent_ok = true;
    for (bool recovered_debt : {false, true})
        for (bool finish_before_foreign : {false, true})
            independent_ok = CheckPreparedBottomDuringUnrelatedMigration(
                recovered_debt, finish_before_foreign) && independent_ok;
    if (!independent_ok) return 1;
    for (unsigned bpe : {2u, 3u, 7u, 8u, 9u, 15u, 16u, 17u, 23u, 24u, 31u, 32u, 33u})
        for (bool upper_empty : {false, true})
            if (!CheckPackedSplitWidths(bpe, upper_empty)) return 1;
    for (bool append : {false, true}) {
        if (!CheckFusedSplitReference(append, false, false, 1) ||
            !CheckFusedSplitReference(append, true, false, 1) ||
            !CheckFusedSplitReference(append, false, true, 1) ||
            !CheckFusedSplitReference(append, false, false, 2)) return 1;
    }
    if (!CheckFusedSplitConcurrent() || !CheckFusedSplitSourceAliases()) return 1;
    for (unsigned bits : {1u, 2u, 10u, 11u, 12u}) {
        if (!CheckSparseWiden(bits)) return 1;
    }
    constexpr uint16_t kBottom = 11;
    constexpr uint32_t kBottomLevel = 0;
    axiom::TRLMap::LevelConfig upper;
    upper.bitSpacePower = 14;
    upper.lookaheadBits = 6;  // K=20 raises the bottom's K=19 contract by one.
    upper.valueBits = 1;
    upper.valueMin = 12;
    upper.valueMax = 13;
    axiom::TRLMap::LevelConfig bottom;
    bottom.bitSpacePower = 14;
    bottom.lookaheadBits = 5;
    bottom.valueBits = 0;
    bottom.valueMin = kBottom;
    bottom.valueMax = kBottom;

    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!map.AddLevel(upper)) {
        std::cerr << "could not add higher-K physical level\n";
        return 1;
    }
    map.SetInsertDeltaCap(0);

    const size_t kRoutes = FirstPopulationRequiringQuotient(
        bottom.bitSpacePower + 1u);
    std::vector<uint64_t> hashes;
    hashes.reserve(kRoutes);
    std::mt19937_64 rng(0x4c415a5957494445ULL);
    for (size_t i = 0; i < kRoutes; ++i) hashes.push_back(rng());
    map.PutHashBatch(hashes.data(), hashes.size(), kBottom, std::string());

    if (!map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, hashes.size())) {
        std::cerr << "could not begin lazy stable-bottom widen\n";
        return 1;
    }
    const auto pending = map.GetLevelLayout();
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        const unsigned child_bits = map.MinChunkPrefixBitsWidthFrozen({kBottom});
        const unsigned parent_bits = map.MinChunkPrefixBitsWidthFrozen({kBottom}, true);
        if (child_bits != parent_bits + 1) {
            std::cerr << "streaming domains must include whole lazy parents\n";
            return 1;
        }
    }
    if (pending.size() != 2 ||
        pending[kBottomLevel].cfg.bitSpacePower != 15 ||
        pending[kBottomLevel].cfg.lookaheadBits != 5 ||
        pending[kBottomLevel].minValueWidth != 5 ||
        pending[kBottomLevel].cfg.alt_width != 4 ||
        !pending[kBottomLevel].cfg.alt_width_active ||
        !map.ValueWidthRefreshActive(kBottom)) {
        std::cerr << "lazy successor geometry/epoch not visible\n";
        return 1;
    }
    // Independent geometry changes on an unrelated empty level publish while
    // the bottom parent-authority epoch remains live. Completion must adopt
    // them instead of replacing either snapshot.
    if (!map.ResizeEmptyLevel(1, upper.bitSpacePower,
                             upper.lookaheadBits) ||
        !map.ResizeEmptyLevel(1, upper.bitSpacePower + 1,
                              upper.lookaheadBits - 1)) {
        std::cerr << "unrelated empty-level geometry did not publish\n";
        return 1;
    }
    if (!map.WidenLevelValueSpace(1, 4)) {
        std::cerr << "unrelated empty-level value space did not publish\n";
        return 1;
    }
    const auto still_pending = map.GetLevelLayout();
    if (still_pending.size() != 2 ||
        still_pending[kBottomLevel].cfg.bitSpacePower != 15 ||
        !still_pending[kBottomLevel].cfg.alt_width_active ||
        still_pending[1].cfg.bitSpacePower != upper.bitSpacePower + 1 ||
        still_pending[1].cfg.lookaheadBits != upper.lookaheadBits - 1 ||
        still_pending[1].cfg.valueMax != upper.valueMin + 3) {
        std::cerr << "unrelated geometry replaced lazy migration snapshot\n";
        return 1;
    }
    const auto migration_memory = map.GetMemoryBreakdown();
    if (!migration_memory.migrating || migration_memory.staging_entries != 0) {
        std::cerr << "lazy widen copied routes before first touch\n";
        return 1;
    }

    // Hash order is also old-parent order.  Refresh one half first and verify
    // readers can cross the mixed old/successor authority boundary with no
    // misses before the remaining parents have been touched.
    std::sort(hashes.begin(), hashes.end());
    const size_t mid = hashes.size() / 2;
    auto relocate = [&](size_t begin, size_t end) {
        std::vector<uint64_t> batch(hashes.begin() + begin,
                                    hashes.begin() + end);
        std::vector<uint8_t> provenance(batch.size(), 1);
        {
            auto freeze = map.AcquireSweepWidthFreeze();
            const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
                batch.data(), provenance.data(), batch.size(), 1,
                kBottom, std::vector<uint16_t>{kBottom});
            if (stats.source_routes != batch.size() ||
                stats.reused_routes != batch.size() ||
                stats.refreshed_routes != batch.size() ||
                stats.inserted_routes != 0 || stats.removed_routes != 0) {
                std::cerr << "unexpected lazy relocation accounting\n";
                return false;
            }
        }
        return true;
    };
    if (!relocate(0, mid)) return 1;
    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing across lazy authority boundary\n";
            return 1;
        }
    }

    // Adjacent ranges can land in the same old parent at a cut.  Let four
    // relocation workers race those claims while readers continuously sample
    // both already-migrated and still-old parents.
    std::atomic<bool> stop_readers{false};
    std::atomic<uint64_t> missing{0};
    std::thread reader([&] {
        std::mt19937_64 rr(0x524541444552ULL);
        while (!stop_readers.load(std::memory_order_acquire)) {
            const uint64_t hash = hashes[rr() % hashes.size()];
            if (!HasValue(map.GetByHash(hash), kBottom))
                missing.fetch_add(1, std::memory_order_relaxed);
        }
    });
    std::atomic<bool> workers_ok{true};
    std::vector<std::thread> workers;
    for (size_t part = 0; part < 4; ++part) {
        const size_t begin = mid + (hashes.size() - mid) * part / 4;
        const size_t end = mid + (hashes.size() - mid) * (part + 1) / 4;
        workers.emplace_back([&, begin, end] {
            if (!relocate(begin, end))
                workers_ok.store(false, std::memory_order_release);
        });
    }
    for (auto& worker : workers) worker.join();
    stop_readers.store(true, std::memory_order_release);
    reader.join();
    if (!workers_ok.load(std::memory_order_acquire) ||
        missing.load(std::memory_order_relaxed) != 0) {
        std::cerr << "concurrent lazy split/read failure missing="
                  << missing.load(std::memory_order_relaxed) << '\n';
        return 1;
    }

    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after concurrent lazy split\n";
            return 1;
        }
    }

    map.FinishValueWidthRefresh(kBottom);
    const auto settled = map.GetMemoryBreakdown();
    const auto settled_layout = map.GetLevelLayout();
    if (settled.migrating || settled.staging_entries != 0 ||
        map.ValueWidthRefreshActive(kBottom) || settled_layout.size() != 2 ||
        settled_layout[1].cfg.bitSpacePower != upper.bitSpacePower + 1 ||
        settled_layout[1].cfg.lookaheadBits != upper.lookaheadBits - 1 ||
        settled_layout[1].cfg.valueMax != upper.valueMin + 3) {
        std::cerr << "lazy widen did not settle/retire staging ownership\n";
        return 1;
    }
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.CountPackedEntriesForValuesWidthFrozen({kBottom}) != kRoutes) {
            std::cerr << "lazy widen route conservation failed\n";
            return 1;
        }
    }
    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after lazy widen completion\n";
            return 1;
        }
    }

    // Completion must also own the cold-parent case: a fold is allowed to
    // emit only a narrow hash interval, so parents outside that interval have
    // no demand-side worker to claim them.  Finish performs that bounded tail
    // directly into the same successor, without a shadow population or a
    // second unification copy.
    axiom::TRLMap tail_map(
        std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!tail_map.AddLevel(upper)) {
        std::cerr << "could not add tail higher-K level\n";
        return 1;
    }
    tail_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> tail_hashes(hashes.begin(), hashes.begin() + 1000);
    for (uint64_t& hash : tail_hashes) {
        hash &= UINT64_C(0x0fffffffffffffff);  // one old parent only
    }
    tail_map.PutHashBatch(tail_hashes.data(), tail_hashes.size(), kBottom,
                          std::string());
    if (!tail_map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, kRoutes)) {
        std::cerr << "could not begin tail lazy widen\n";
        return 1;
    }
    std::sort(tail_hashes.begin(), tail_hashes.end());
    {
        std::vector<uint64_t> batch = tail_hashes;
        std::vector<uint8_t> provenance(batch.size(), 1);
        auto freeze = tail_map.AcquireSweepWidthFreeze();
        const auto stats = tail_map.RelocatePublishedHashBatchWidthFrozen(
            batch.data(), provenance.data(), batch.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != batch.size()) {
            std::cerr << "tail fixture did not refresh touched routes\n";
            return 1;
        }
    }
    tail_map.FinishValueWidthRefresh(kBottom);
    {
        auto freeze = tail_map.AcquireSweepWidthFreeze();
        if (tail_map.CountPackedEntriesForValuesWidthFrozen({kBottom}) !=
            tail_hashes.size()) {
            std::cerr << "tail completion route conservation failed\n";
            return 1;
        }
    }
    for (uint64_t hash : tail_hashes) {
        if (!HasValue(tail_map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after lazy tail completion\n";
            return 1;
        }
    }

    // A bottom may cross more than one quotient-capacity boundary between
    // full-hash folds. Publish the complete jump in one parent namespace: a
    // one-bit successor would remain above the requested fill target and used
    // to make preparation abort at scale.
    axiom::TRLMap::LevelConfig jump_bottom;
    jump_bottom.bitSpacePower = 10;
    jump_bottom.lookaheadBits = 6;
    jump_bottom.valueBits = 0;
    jump_bottom.valueMin = kBottom;
    jump_bottom.valueMax = kBottom;
    axiom::TRLMap jump_map(
        std::vector<axiom::TRLMap::LevelConfig>{jump_bottom});
    jump_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> jump_hashes(hashes.begin(), hashes.begin() + 700);
    jump_map.PutHashBatch(jump_hashes.data(), jump_hashes.size(), kBottom,
                          std::string());
    const uint64_t jump_projected = FirstPopulationRequiringQuotient(
        jump_bottom.bitSpacePower + 2u);
    uint32_t jump_keff = 0;
    if (jump_map.PrepareLevelCapacityForRegeneration(
            0, jump_projected, 20, &jump_keff) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        jump_keff != 20) {
        std::cerr << "multi-bit bottom capacity preparation failed\n";
        return 1;
    }
    const auto jump_pending = jump_map.GetLevelLayout();
    const auto jump_memory = jump_map.GetMemoryBreakdown();
    if (jump_pending.size() != 1 ||
        jump_pending[0].cfg.bitSpacePower != 12 ||
        jump_pending[0].cfg.lookaheadBits != 8 ||
        jump_pending[0].cfg.alt_width != 4 ||
        !jump_pending[0].cfg.alt_width_active ||
        !jump_memory.migrating || jump_memory.staging_entries != 0) {
        std::cerr << "multi-bit bottom successor geometry is wrong\n";
        return 1;
    }
    std::sort(jump_hashes.begin(), jump_hashes.end());
    {
        std::vector<uint8_t> provenance(jump_hashes.size(), 1);
        auto freeze = jump_map.AcquireSweepWidthFreeze();
        const auto stats = jump_map.RelocatePublishedHashBatchWidthFrozen(
            jump_hashes.data(), provenance.data(), jump_hashes.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != jump_hashes.size()) {
            std::cerr << "multi-bit bottom refresh lost routes\n";
            return 1;
        }
    }
    jump_map.FinishValueWidthRefresh(kBottom);
    const auto jump_settled = jump_map.GetMemoryBreakdown();
    if (jump_settled.migrating || jump_settled.staging_entries != 0) {
        std::cerr << "multi-bit bottom migration did not settle\n";
        return 1;
    }
    for (uint64_t hash : jump_hashes) {
        if (!HasValue(jump_map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after multi-bit bottom completion\n";
            return 1;
        }
    }

    // K growth is an independent reason to open the same lazy quotient epoch.
    // The resident table is deliberately far below its capacity threshold, so
    // this cannot pass by accidentally exercising the capacity trigger.
    axiom::TRLMap k_only_map(
        std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!k_only_map.AddLevel(upper)) {
        std::cerr << "could not add K-only higher-K level\n";
        return 1;
    }
    k_only_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> k_only_hashes(hashes.begin(), hashes.begin() + 1000);
    k_only_map.PutHashBatch(k_only_hashes.data(), k_only_hashes.size(),
                            kBottom, std::string());
    if (!k_only_map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, k_only_hashes.size(), 20)) {
        std::cerr << "K-only growth did not begin lazy widen\n";
        return 1;
    }
    uint32_t prepared_keff = 0;
    const auto advanced_intent =
        k_only_map.PrepareLevelCapacityForRegeneration(
            kBottomLevel, k_only_hashes.size(), 21,
            &prepared_keff);
    if (advanced_intent !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        prepared_keff != 20) {
        std::cerr << "published K intent was confused with a missing intent\n";
        return 1;
    }
    if (k_only_map.PrepareLevelCapacityForRegeneration(
            1, 1, 20, nullptr) !=
        axiom::TRLMap::RegenerationCapacityResult::kImpossible) {
        std::cerr << "stable-bottom API accepted a multi-value upper level\n";
        return 1;
    }
    const auto k_only_pending = k_only_map.GetLevelLayout();
    const auto k_only_memory = k_only_map.GetMemoryBreakdown();
    if (k_only_pending[kBottomLevel].cfg.bitSpacePower != 15 ||
        k_only_pending[kBottomLevel].cfg.lookaheadBits != 5 ||
        k_only_pending[kBottomLevel].cfg.alt_width != 4 ||
        !k_only_pending[kBottomLevel].cfg.alt_width_active ||
        !k_only_memory.migrating || k_only_memory.staging_entries != 0) {
        std::cerr << "K-only successor was not prepared without route replay\n";
        return 1;
    }
    std::sort(k_only_hashes.begin(), k_only_hashes.end());
    {
        std::vector<uint8_t> provenance(k_only_hashes.size(), 1);
        auto freeze = k_only_map.AcquireSweepWidthFreeze();
        const auto stats = k_only_map.RelocatePublishedHashBatchWidthFrozen(
            k_only_hashes.data(), provenance.data(), k_only_hashes.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != k_only_hashes.size()) {
            std::cerr << "K-only fold did not replenish touched routes\n";
            return 1;
        }
    }
    k_only_map.FinishValueWidthRefresh(kBottom);
    for (uint64_t hash : k_only_hashes) {
        if (!HasValue(k_only_map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after K-only lazy completion\n";
            return 1;
        }
    }
    // The advanced target observed above belongs to the next fold. Once the
    // prepared K=20 epoch commits, that next fold can stage K=21 normally.
    prepared_keff = 0;
    if (k_only_map.PrepareLevelCapacityForRegeneration(
            kBottomLevel, k_only_hashes.size(), 21,
            &prepared_keff) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        prepared_keff != 21) {
        std::cerr << "next K epoch was not prepared after prior completion\n";
        return 1;
    }
    {
        std::vector<uint8_t> provenance(k_only_hashes.size(), 1);
        auto freeze = k_only_map.AcquireSweepWidthFreeze();
        const auto stats = k_only_map.RelocatePublishedHashBatchWidthFrozen(
            k_only_hashes.data(), provenance.data(), k_only_hashes.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != k_only_hashes.size()) {
            std::cerr << "next K epoch did not replenish touched routes\n";
            return 1;
        }
    }
    k_only_map.FinishValueWidthRefresh(kBottom);

    // Stable-bottom debt is measured from the last full-hash regeneration
    // floor, not from an assumed one-bit bound on database growth between
    // folds.  Drive the distinct sketch far enough to advance global K by
    // multiple epochs while the stable population remains at K=21.  This is
    // pending causal debt; falling below the witnessed floor is hard drift.
    std::vector<uint64_t> epoch_hashes(300000);
    for (uint64_t& hash : epoch_hashes) hash = rng();
    axiom::TRLMap::LevelConfig epoch_bottom = bottom;
    epoch_bottom.bitSpacePower = 18;
    epoch_bottom.lookaheadBits = 3;  // witnessed K=21
    axiom::TRLMap epoch_map(
        std::vector<axiom::TRLMap::LevelConfig>{epoch_bottom}, 1, "", false,
        0.05, 21);
    epoch_map.SetInsertDeltaCap(0);
    epoch_map.PutHashBatch(epoch_hashes.data(), epoch_hashes.size(), kBottom,
                           std::string());
    epoch_map.StartLevelLoadWorkers(0.0, std::chrono::milliseconds(100), 0.0,
                                    0.05, [] { return true; });
    const std::string pending_diag = epoch_map.DrainDiagString();
    epoch_map.StopLevelLoadWorkers();
    if (pending_diag.find("K_FIELD_DRIFT_LEVELS=0") == std::string::npos ||
        pending_diag.find("K_FIELD_PENDING_LEVELS=1") == std::string::npos ||
        pending_diag.find("K_FIELD_PENDING_BITS=2") == std::string::npos ||
        pending_diag.find("K_FIELD_PENDING_MAX_BITS=2") == std::string::npos) {
        std::cerr << "multi-epoch stable-bottom debt was misclassified: "
                  << pending_diag << '\n';
        return 1;
    }

    axiom::TRLMap drift_map(
        std::vector<axiom::TRLMap::LevelConfig>{epoch_bottom}, 1, "", false,
        0.05, 22);
    drift_map.SetInsertDeltaCap(0);
    drift_map.PutHashBatch(epoch_hashes.data(), epoch_hashes.size(), kBottom,
                           std::string());
    drift_map.StartLevelLoadWorkers(0.0, std::chrono::milliseconds(100), 0.0,
                                    0.05, [] { return true; });
    const std::string drift_diag = drift_map.DrainDiagString();
    drift_map.StopLevelLoadWorkers();
    if (drift_diag.find("K_FIELD_DRIFT_LEVELS=1") == std::string::npos ||
        drift_diag.find("K_FIELD_PENDING_LEVELS=0") == std::string::npos) {
        std::cerr << "below-floor stable-bottom drift was not rejected: "
                  << drift_diag << '\n';
        return 1;
    }

    // Metadata published for an unrelated level while the bottom successor is
    // visible must survive final promotion without mutating that RCU-visible
    // successor in place.
    axiom::TRLMap metadata_map(
        std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!metadata_map.AddLevel(upper)) {
        std::cerr << "could not add metadata higher-K level\n";
        return 1;
    }
    metadata_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> metadata_hashes = hashes;
    metadata_map.PutHashBatch(metadata_hashes.data(), metadata_hashes.size(),
                              kBottom, std::string());
    if (!metadata_map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, metadata_hashes.size())) {
        std::cerr << "could not begin metadata lazy widen\n";
        return 1;
    }
    metadata_map.SetLevelReadSuppressed(1, true);
    metadata_map.SetValueReadSuppressed(12, true);
    std::sort(metadata_hashes.begin(), metadata_hashes.end());
    {
        std::vector<uint8_t> provenance(metadata_hashes.size(), 1);
        auto freeze = metadata_map.AcquireSweepWidthFreeze();
        const auto stats = metadata_map.RelocatePublishedHashBatchWidthFrozen(
            metadata_hashes.data(), provenance.data(), metadata_hashes.size(),
            1, kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != metadata_hashes.size()) {
            std::cerr << "metadata fixture did not replenish bottom routes\n";
            return 1;
        }
    }
    metadata_map.FinishValueWidthRefresh(kBottom);
    const auto metadata_layout = metadata_map.GetLevelLayout();
    if (metadata_layout.size() != 2 ||
        !metadata_layout[1].cfg.read_suppressed ||
        (metadata_layout[1].cfg.read_suppressed_values & 1u) == 0) {
        std::cerr << "concurrent upper metadata lost at lazy promotion\n";
        return 1;
    }
    for (uint64_t hash : metadata_hashes) {
        if (!HasValue(metadata_map.GetByHash(hash), kBottom)) {
            std::cerr << "metadata promotion lost replenished bottom route\n";
            return 1;
        }
    }

    std::cout << "TRLMap lazy stable-bottom widen test passed\n";
    return 0;
}
