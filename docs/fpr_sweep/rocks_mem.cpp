// RocksDB memory footprint under churn, matched to axiom --test-churn's RSS
// decomposition. Out-of-the-box (leveled) config + 10-bit bloom + pre-generated
// keys, measured the SAME way as axiom: baseline RSS after all keys resident but
// DB empty, then RSS after load+churn+drain (before any read verification), then
// malloc_trim to expose returnable allocator slack. Plus RocksDB's own internal
// memory breakdown via DB properties.
#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/table.h>
#include <rocksdb/filter_policy.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <malloc.h>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace rocksdb;

static const int kKeyLen = 24;  // 16 random prefix + 8 counter (big-endian), matches axiom

static std::string make_key(uint64_t counter, std::mt19937_64& r) {
    std::string k(kKeyLen, '\0');
    std::uniform_int_distribution<int> b(0, 255);
    for (int j = 0; j < kKeyLen - 8; j++) k[j] = (char)b(r);
    for (int j = 0; j < 8; j++) k[kKeyLen - 8 + j] = (char)(counter >> (8 * (7 - j)));
    return k;
}

// /proc/self/status field in kB.
static uint64_t proc_kb(const char* field) {
    std::ifstream st("/proc/self/status");
    std::string line; std::string key = std::string(field) + ":";
    while (std::getline(st, line))
        if (line.rfind(key, 0) == 0) {
            uint64_t v = 0; for (char c : line) if (c >= '0' && c <= '9') v = v * 10 + (c - '0');
            return v;
        }
    return 0;
}
// /proc/self/smaps_rollup: total Rss and Anonymous (kB). File-backed = Rss-Anon.
static void proc_smaps(uint64_t& rss_kb, uint64_t& anon_kb) {
    std::ifstream st("/proc/self/smaps_rollup");
    std::string line; rss_kb = 0; anon_kb = 0;
    while (std::getline(st, line)) {
        if (line.rfind("Rss:", 0) == 0) { uint64_t v=0; for (char c:line) if (c>='0'&&c<='9') v=v*10+(c-'0'); rss_kb=v; }
        else if (line.rfind("Anonymous:", 0) == 0) { uint64_t v=0; for (char c:line) if (c>='0'&&c<='9') v=v*10+(c-'0'); anon_kb=v; }
    }
}
static uint64_t int_prop(DB* db, const char* p) {
    uint64_t v = 0; db->GetIntProperty(p, &v); return v;
}

int main(int argc, char** argv) {
    uint64_t seed = 42, load_n = 5000000, churn_ops = 500000;
    double update_frac = 0.5, bloom_bits = 10.0;
    std::string dbdir = "/root/rocksdb_data_mem";
    bool universal = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--load") load_n = std::stoull(argv[++i]);
        else if (a == "--churn-ops") churn_ops = std::stoull(argv[++i]);
        else if (a == "--seed") seed = std::stoull(argv[++i]);
        else if (a == "--bloom-bits") bloom_bits = std::stod(argv[++i]);
        else if (a == "--dbdir") dbdir = argv[++i];
        else if (a == "--universal") universal = true;
    }

    DestroyDB(dbdir, Options());

    // Out-of-the-box options: leveled compaction, default 64MB write buffer, WAL on.
    // Only deviation is a 10-bit bloom (the standard filter you'd deploy).
    Options opt;
    opt.create_if_missing = true;
    if (universal) opt.compaction_style = kCompactionStyleUniversal;  // optional mirror of size-tiered
    BlockBasedTableOptions bbt;
    bbt.filter_policy.reset(NewBloomFilterPolicy(bloom_bits, false));
    // cache_index_and_filter_blocks default = false: index+filter live in the table
    // readers (resident), counted honestly in estimate-table-readers-mem.
    opt.table_factory.reset(NewBlockBasedTableFactory(bbt));

    DB* db = nullptr;
    Status s = DB::Open(opt, dbdir, &db);
    if (!s.ok()) { fprintf(stderr, "open: %s\n", s.ToString().c_str()); return 1; }
    WriteOptions wo;  // WAL enabled (out-of-the-box durability)

    // Pre-generate EVERY key (load + all potential churn inserts) up front, so the
    // key store is resident BEFORE the baseline and cancels in the delta.
    std::mt19937_64 keyrng(seed ^ 0x9E3779B97F4A7C15ULL);
    std::vector<std::string> keys(load_n + churn_ops);
    for (size_t j = 0; j < keys.size(); j++) keys[j] = make_key((uint64_t)j, keyrng);
    const uint64_t rss0_kb = proc_kb("VmRSS");
    uint64_t rss0_smaps = 0, anon0_kb = 0; proc_smaps(rss0_smaps, anon0_kb);
    fprintf(stderr, "pre-generated %zu keys; RSS baseline %.4f GB, anon %.4f GB\n",
            keys.size(), rss0_kb / 1048576.0, anon0_kb / 1048576.0);

    std::mt19937_64 vr(seed * 2654435761ULL);
    std::uniform_int_distribution<int> vlen(16, 128), b(0, 255);
    auto do_put = [&](const std::string& k) {
        std::string v(vlen(vr), '\0');
        for (auto& c : v) c = (char)b(vr);
        db->Put(wo, k, v);
    };

    // Load, with rate ticks matching the axiom harness (every 2M keys).
    auto t0 = std::chrono::steady_clock::now();
    auto elapsed_s = [&]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0).count() / 1000.0;
    };
    uint64_t last_i = 0; double last_t = 0.0;
    for (uint64_t i = 0; i < load_n; i++) {
        do_put(keys[i]);
        if ((i + 1) % 2000000 == 0) {
            const double now = elapsed_s();
            const double rate = now > last_t ? (double)(i + 1 - last_i) / (now - last_t) : 0.0;
            fprintf(stderr, "  [%.2f s] loaded %llu/%llu (%.0f puts/s)\n",
                    now, (unsigned long long)(i + 1), (unsigned long long)load_n, rate);
            last_i = i + 1; last_t = now;
        }
    }
    fprintf(stderr, "  [%.2f s] load done (%llu keys, avg %.0f puts/s)\n",
            elapsed_s(), (unsigned long long)load_n,
            elapsed_s() > 0 ? (double)load_n / elapsed_s() : 0.0);

    // Churn: 50% updates (reuse a live key), 50% inserts (next pre-gen key).
    std::mt19937_64 cr(seed * 40503ULL);
    uint64_t live = load_n, insert_cursor = load_n;
    for (uint64_t i = 0; i < churn_ops; i++) {
        bool update = (cr() % 1000) < (uint64_t)(update_frac * 1000) && live > 0;
        if (update) do_put(keys[cr() % live]);
        else { do_put(keys[insert_cursor]); insert_cursor++; live = insert_cursor; }
    }
    fprintf(stderr, "churn done (%llu live keys)\n", (unsigned long long)live);

    // Drain to quiescence: flush memtables, then wait until no flush/compaction is
    // pending or running (matches axiom's post-churn drain).
    db->Flush(FlushOptions());
    int stable = 0;
    while (stable < 5) {
        uint64_t pend = int_prop(db, "rocksdb.compaction-pending")
                      + int_prop(db, "rocksdb.mem-table-flush-pending")
                      + int_prop(db, "rocksdb.num-running-compactions")
                      + int_prop(db, "rocksdb.num-running-flushes");
        if (pend == 0) stable++; else stable = 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    fprintf(stderr, "drain quiesced\n");

    // RSS after execution, before any read verification. Same decomposition as axiom.
    const uint64_t rss1_kb = proc_kb("VmRSS");
    uint64_t rss1_smaps = 0, anon1_kb = 0; proc_smaps(rss1_smaps, anon1_kb);

    // RocksDB internal memory (bytes). table-readers = index+filter+metadata held
    // resident (cache_index_and_filter=false). block-cache = data blocks cached.
    const uint64_t table_readers = int_prop(db, "rocksdb.estimate-table-readers-mem");
    const uint64_t block_cache   = int_prop(db, "rocksdb.block-cache-usage");
    const uint64_t memtables     = int_prop(db, "rocksdb.cur-size-all-mem-tables");
    const uint64_t total_sst     = int_prop(db, "rocksdb.total-sst-files-size");
    // On-disk filter/index split from table properties (resident ~= these since
    // cache_index_and_filter=false). filter=bloom, index=block index (~axiom fences).
    uint64_t phys_entries = 0, filter_bytes = 0, index_bytes = 0;
    {
        TablePropertiesCollection props;
        if (db->GetPropertiesOfAllTables(&props).ok())
            for (const auto& kv : props) {
                phys_entries += kv.second->num_entries;
                filter_bytes += kv.second->filter_size;
                index_bytes  += kv.second->index_size;
            }
    }

    const double GB = 1073741824.0;
    const double N = (double)live;
    auto bpk = [&](double bytes) { return 8.0 * bytes / N; };
    const double d_total = (double)((int64_t)rss1_smaps - (int64_t)rss0_smaps) * 1024.0;
    const double d_anon  = (double)((int64_t)anon1_kb   - (int64_t)anon0_kb)   * 1024.0;
    const double d_file  = d_total - d_anon;

    printf("  === ROCKS RSS decomposition (post-drain, pre-verification), live keys %llu ===\n",
           (unsigned long long)live);
    printf("  config: %s compaction, %.0f-bit bloom, out-of-the-box\n",
           universal ? "universal" : "leveled", bloom_bits);
    printf("  VmRSS0 %.4f GB, VmRSS1 %.4f GB\n", rss0_kb/1048576.0, rss1_kb/1048576.0);
    printf("  delta whole-DB  : %.4f GB = %.4f bits/key\n", d_total/GB, bpk(d_total));
    printf("  delta anon(heap): %.4f GB = %.4f bits/key  [real, non-reclaimable]\n", d_anon/GB, bpk(d_anon));
    printf("  delta file-back : %.6f GB = %.4f bits/key  [mmap'd SSTs, reclaimable OS cache]\n", d_file/GB, bpk(d_file));
    printf("  rocks internal  : table-readers(index+filter) %.4f b/k | block-cache %.4f b/k | memtables %.4f b/k\n",
           bpk((double)table_readers), bpk((double)block_cache), bpk((double)memtables));
    printf("    of which: bloom-filter %.4f b/k | block-index %.4f b/k (on-disk sizes, ~resident)\n",
           bpk((double)filter_bytes), bpk((double)index_bytes));
    printf("  on-disk total-sst %.4f GB = %.2f b/k ; phys_entries %llu (space-amp %.3f)\n",
           total_sst/GB, bpk((double)total_sst),
           (unsigned long long)phys_entries, N ? (double)phys_entries / N : 0.0);

    malloc_trim(0);
    const uint64_t rssT_kb = proc_kb("VmRSS");
    uint64_t rssT_smaps = 0, anonT_kb = 0; proc_smaps(rssT_smaps, anonT_kb);
    const double dT_total = (double)((int64_t)rssT_smaps - (int64_t)rss0_smaps) * 1024.0;
    const double dT_anon  = (double)((int64_t)anonT_kb   - (int64_t)anon0_kb)   * 1024.0;
    printf("  after malloc_trim(0): VmRSS %.4f GB | delta whole-DB %.4f GB = %.4f b/k | delta anon %.4f GB = %.4f b/k\n",
           rssT_kb/1048576.0, dT_total/GB, bpk(dT_total), dT_anon/GB, bpk(dT_anon));
    printf("  ROCKS-SWEEP live=%llu whole_bpk=%.4f post_trim_bpk=%.4f table_readers_bpk=%.4f "
           "filter_bpk=%.4f index_bpk=%.4f memtable_bpk=%.4f blockcache_bpk=%.4f\n",
           (unsigned long long)live, bpk(d_total), bpk(dT_total), bpk((double)table_readers),
           bpk((double)filter_bytes), bpk((double)index_bytes), bpk((double)memtables), bpk((double)block_cache));

    delete db;
    DestroyDB(dbdir, Options());
    return 0;
}
