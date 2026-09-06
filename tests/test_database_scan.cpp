// Range-scan correctness across memtables, published runs, compaction, and
// restart, checked against an exact in-memory model. Deliberately tiny so the
// disk path is exercised (several flushes and merges) in well under a second.
#include "database.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

using Key = std::vector<uint8_t>;
using Model = std::map<Key, std::vector<uint8_t>>;

Key EncodeKey(uint64_t value) {
    Key bytes(8);
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

std::vector<uint8_t> MakeValue(uint64_t key, uint64_t version, size_t len) {
    std::vector<uint8_t> v(len);
    for (size_t i = 0; i < len; ++i)
        v[i] = static_cast<uint8_t>((key * 131 + version * 17 + i) & 0xFF);
    return v;
}

bool Put(axiom::Database& db, Model& model, uint64_t key, uint64_t version,
         size_t value_len) {
    const Key k = EncodeKey(key);
    const auto v = MakeValue(key, version, value_len);
    const std::error_code ec = db.Put(k.data(), k.size(), v.data(), v.size());
    if (ec) {
        std::cerr << "Put failed key=" << key << ": " << ec.message() << '\n';
        return false;
    }
    model[k] = v;
    return true;
}

bool CheckScan(axiom::Database& db, const Model& model, const Key& start,
               size_t limit, const char* label) {
    std::vector<axiom::Database::ScanRecord> got;
    std::error_code ec;
    if (!db.Scan(start.empty() ? nullptr : start.data(), start.size(), limit,
                 got, ec)) {
        std::cerr << label << ": Scan failed: " << ec.message() << '\n';
        return false;
    }
    std::vector<std::pair<Key, std::vector<uint8_t>>> want;
    for (auto it = model.lower_bound(start); it != model.end() && want.size() < limit; ++it)
        want.push_back(*it);
    if (got.size() != want.size()) {
        std::cerr << label << ": count mismatch got=" << got.size()
                  << " want=" << want.size() << " limit=" << limit << '\n';
        return false;
    }
    for (size_t i = 0; i < got.size(); ++i) {
        if (got[i].key != want[i].first) {
            std::cerr << label << ": key mismatch at " << i << '\n';
            return false;
        }
        if (got[i].value != want[i].second) {
            std::cerr << label << ": value mismatch at " << i << " key="
                      << std::hex;
            for (uint8_t b : got[i].key) std::cerr << static_cast<unsigned>(b);
            std::cerr << std::dec << " got_len=" << got[i].value.size()
                      << " want_len=" << want[i].second.size() << '\n';
            return false;
        }
    }
    return true;
}

bool CheckMany(axiom::Database& db, const Model& model, std::mt19937_64& rng,
               uint64_t key_space, const char* label) {
    // Random starts (including absent keys), random limits, plus the edges.
    for (int i = 0; i < 200; ++i) {
        const uint64_t k = rng() % (key_space + 16);
        const size_t limit = 1 + rng() % 120;
        if (!CheckScan(db, model, EncodeKey(k), limit, label)) return false;
    }
    if (!CheckScan(db, model, Key{}, 37, label)) return false;
    if (!CheckScan(db, model, EncodeKey(0), 1, label)) return false;
    if (!CheckScan(db, model, EncodeKey(key_space + 1000), 10, label)) return false;
    if (!CheckScan(db, model, Key{}, model.size() + 5, label)) return false;
    std::vector<axiom::Database::ScanRecord> none;
    std::error_code ec;
    if (!db.Scan(nullptr, 0, 0, none, ec) || ec || !none.empty()) {
        std::cerr << label << ": zero-limit scan misbehaved\n";
        return false;
    }
    return true;
}

axiom::DatabaseConfig Config(const std::string& dir, bool aligned,
                             size_t page_cache_bytes = 0) {
    axiom::DatabaseConfig c;
    c.data_directory = dir;
    c.page_cache_bytes = page_cache_bytes;
    c.disable_wal = true;
    c.size_tiered = true;
    c.fixed_run_size = true;
    c.align_small_records = aligned;
    c.k_l0 = 4;
    c.k_general = 4;
    c.l0_max_generations = 4;
    c.num_memtables = 4;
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

bool RunCase(bool aligned, size_t value_len, uint64_t key_space,
             const char* label, size_t page_cache_bytes = 0) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("axiom-scan-" + std::string(label) + "-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code e; std::filesystem::remove_all(path, e); }
    } cleanup{dir};
    std::error_code rm;
    std::filesystem::remove_all(dir, rm);

    std::mt19937_64 rng(0x5eed + key_space);
    Model model;
    const auto config = Config(dir.string(), aligned, page_cache_bytes);
    {
        axiom::Database db(config);
        // Phase A: memtable only, inserted in shuffled order with overwrites.
        std::vector<uint64_t> keys(key_space);
        for (uint64_t i = 0; i < key_space; ++i) keys[i] = i;
        std::shuffle(keys.begin(), keys.end(), rng);
        for (uint64_t k : keys) if (!Put(db, model, k, 1, value_len)) return false;
        for (int i = 0; i < 64; ++i) {
            const uint64_t k = rng() % key_space;
            if (!Put(db, model, k, 2 + i, value_len)) return false;
        }
        if (!CheckMany(db, model, rng, key_space, "memtable")) return false;

        // Phase B: force everything to disk, then scan runs only.
        db.ForceFlush();
        if (!CheckMany(db, model, rng, key_space, "flushed")) return false;

        // Phase C: newer versions in memory over older versions on disk, plus
        // fresh keys past the old maximum, plus enough volume for more flushes
        // and a merge (k_l0 = 4 with 256 KiB shards).
        for (uint64_t round = 0; round < 6; ++round) {
            for (int i = 0; i < 400; ++i) {
                const uint64_t k = rng() % (key_space + 64);
                if (!Put(db, model, k, 100 + round, value_len)) return false;
            }
            if (!CheckMany(db, model, rng, key_space, "mixed")) return false;
            if (round % 2 == 1) db.ForceFlush();
        }
        db.ForceFlush();
        if (!CheckMany(db, model, rng, key_space, "settled")) return false;
        db.Shutdown();
    }
    {
        axiom::Database db(config);
        if (!CheckMany(db, model, rng, key_space, "reopened")) return false;
        const auto stats = db.GetScanStats();
        if (stats.scans == 0 || stats.items == 0 || stats.pages_read == 0) {
            std::cerr << label << ": scan stats did not count\n";
            return false;
        }
        if (page_cache_bytes > 0) {
            // The reopened database re-reads every run from disk once and then
            // serves repeats from the cache; zero hits would mean the cache is
            // not consulted on this path at all.
            const auto pc = db.GetPageCacheStats();
            if (pc.hits == 0 || pc.inserts == 0) {
                std::cerr << label << ": page cache never hit (hits=" << pc.hits
                          << " inserts=" << pc.inserts << ")\n";
                return false;
            }
            std::cout << label << ": page cache hits=" << pc.hits << " misses=" << pc.misses
                      << " inserts=" << pc.inserts << " evictions=" << pc.evictions
                      << " drops=" << pc.drops << "\n";
        }
        db.Shutdown();
    }
    std::cout << label << " passed\n";
    return true;
}

}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    // Aligned pages (the production shape): records never straddle.
    if (!RunCase(true, 120, 6000, "aligned-120b")) return 1;
    // Unaligned pages with records that straddle page boundaries.
    if (!RunCase(false, 700, 3000, "unaligned-700b")) return 1;
    // Oversized values spanning several pages in both layouts.
    if (!RunCase(true, 9000, 400, "aligned-9000b")) return 1;
    if (!RunCase(false, 9000, 400, "unaligned-9000b")) return 1;
    // Page cache on (16 MiB): every phase re-checks the model after flushes,
    // compactions and a reopen, so a stale hit (a page served for a retired or
    // republished run) would surface as a scan mismatch.
    if (!RunCase(true, 120, 6000, "cache-aligned-120b", 16u << 20)) return 1;
    if (!RunCase(false, 700, 3000, "cache-unaligned-700b", 16u << 20)) return 1;
    if (!RunCase(false, 9000, 400, "cache-unaligned-9000b", 16u << 20)) return 1;
    std::cout << "database range scan passed\n";
    return 0;
}
