// RocksDB negative-FPR under churn, matched to axiom --test-churn.
// Measures how many SST bloom filters a guaranteed-absent key falsely passes
// (= wasted block reads) while the DB is actively creating new L0 SSTs.
// Comparable metric to axiom's "mean spurious candidates / negative".
#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/table.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/statistics.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace rocksdb;

static const int kKeyLen = 24;   // 16 random prefix + 8 counter (big-endian), matches axiom

static std::string make_key(uint64_t counter, std::mt19937_64& r) {
    std::string k(kKeyLen, '\0');
    std::uniform_int_distribution<int> b(0, 255);
    for (int j = 0; j < kKeyLen - 8; j++) k[j] = (char)b(r);
    for (int j = 0; j < 8; j++) k[kKeyLen - 8 + j] = (char)(counter >> (8 * (7 - j)));
    return k;
}

int main(int argc, char** argv) {
    uint64_t seed = 42, load_n = 2000000, churn_ops = 8000000;
    double update_frac = 0.5;
    int neg_threads = 2;
    double bloom_bits = 10.0;
    std::string dbdir = "/root/rocksdb_data_fpr";
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--load") load_n = std::stoull(argv[++i]);
        else if (a == "--churn-ops") churn_ops = std::stoull(argv[++i]);
        else if (a == "--seed") seed = std::stoull(argv[++i]);
        else if (a == "--bloom-bits") bloom_bits = std::stod(argv[++i]);
        else if (a == "--dbdir") dbdir = argv[++i];
    }

    DestroyDB(dbdir, Options());

    Options opt;
    opt.create_if_missing = true;
    opt.compaction_style = kCompactionStyleUniversal;
    opt.write_buffer_size = 512 * 1024;      // frequent flushes -> many resident L0 SSTs
    opt.max_write_buffer_number = 4;
    opt.min_write_buffer_number_to_merge = 1;
    opt.use_direct_reads = true;
    opt.statistics = CreateDBStatistics();
    opt.statistics->set_stats_level(StatsLevel::kExceptDetailedTimers);

    BlockBasedTableOptions bbt;
    bbt.filter_policy.reset(NewBloomFilterPolicy(bloom_bits, false));  // swept bits/key
    bbt.cache_index_and_filter_blocks = false;                // filters resident, counted honestly
    bbt.whole_key_filtering = true;
    opt.table_factory.reset(NewBlockBasedTableFactory(bbt));

    DB* db = nullptr;
    Status s = DB::Open(opt, dbdir, &db);
    if (!s.ok()) { fprintf(stderr, "open: %s\n", s.ToString().c_str()); return 1; }

    WriteOptions wo; wo.disableWAL = true;  // WAL durability irrelevant to FPR; keep it fast

    // Load.
    std::mt19937_64 lr(seed);
    std::uniform_int_distribution<int> vlen(16, 128), b(0, 255);
    std::vector<std::string> keys; keys.reserve(load_n + churn_ops);
    for (uint64_t i = 0; i < load_n; i++) {
        std::string k = make_key(i, lr);
        std::string v(vlen(lr), '\0');
        for (auto& c : v) c = (char)b(lr);
        db->Put(wo, k, v);
        keys.push_back(k);
    }
    std::atomic<uint64_t> live{load_n};
    fprintf(stderr, "load done (%llu keys)\n", (unsigned long long)load_n);

    // Negative probers: guaranteed-absent keys (counter suffix disjoint from all
    // inserted), running concurrently with the churn writer below.
    const uint64_t kNegBase = load_n + churn_ops + 1000ULL;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> neg_total{0}, neg_found{0};
    std::vector<std::thread> probers;
    for (int t = 0; t < neg_threads; t++) {
        probers.emplace_back([&, t]() {
            std::mt19937_64 r(seed * 104729 + 17 + t);
            uint64_t ctr = kNegBase + (uint64_t)t * 100000000ULL;
            ReadOptions ro;
            std::string val;
            while (!stop.load(std::memory_order_relaxed)) {
                std::string k = make_key(ctr++, r);
                Status g = db->Get(ro, k, &val);
                neg_total.fetch_add(1, std::memory_order_relaxed);
                if (g.ok()) neg_found.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    // Snapshot bloom tickers AFTER load, BEFORE negative probing, so we count
    // only the probers' filter checks.
    auto T = [&](uint32_t t){ return opt.statistics->getTickerCount(t); };
    const uint64_t u0 = T(BLOOM_FILTER_USEFUL);
    const uint64_t fp0 = T(BLOOM_FILTER_FULL_POSITIVE);
    const uint64_t tp0 = T(BLOOM_FILTER_FULL_TRUE_POSITIVE);

    // Churn writer (this thread): 50% updates (reuse a live key), 50% new inserts.
    std::mt19937_64 cr(seed * 2654435761ULL);
    for (uint64_t i = 0; i < churn_ops; i++) {
        bool update = (cr() % 1000) < (uint64_t)(update_frac * 1000) && live.load() > 0;
        std::string k;
        if (update) { k = keys[cr() % live.load()]; }
        else { k = make_key(load_n + i, cr); keys.push_back(k); live.fetch_add(1); }
        std::string v(vlen(cr), '\0');
        for (auto& c : v) c = (char)b(cr);
        db->Put(wo, k, v);
    }
    fprintf(stderr, "churn done\n");

    // Let negatives keep probing briefly against the churned state, then stop.
    std::this_thread::sleep_for(std::chrono::seconds(2));
    stop.store(true);
    for (auto& th : probers) th.join();

    const uint64_t u1 = T(BLOOM_FILTER_USEFUL);
    const uint64_t fp1 = T(BLOOM_FILTER_FULL_POSITIVE);
    const uint64_t tp1 = T(BLOOM_FILTER_FULL_TRUE_POSITIVE);
    const uint64_t useful = u1 - u0;         // negatives correctly filtered at some SST
    const uint64_t fullpos = fp1 - fp0;      // filter said "present"
    const uint64_t truepos = tp1 - tp0;      // ...and it actually was (should be ~0 for negatives)
    const uint64_t falsepos = fullpos - truepos;  // wasted block reads caused by bloom FPs
    const uint64_t N = neg_total.load();

    // Resident SST count during measurement (the many-filter condition).
    std::string nl0, ntot;
    db->GetProperty("rocksdb.num-files-at-level0", &nl0);
    uint64_t total_sst = 0;
    for (int lvl = 0; lvl < 7; lvl++) {
        std::string p;
        if (db->GetProperty("rocksdb.num-files-at-level" + std::to_string(lvl), &p))
            total_sst += std::stoull(p);
    }

    printf("=== RocksDB negative-FPR under churn ===\n");
    printf("  negatives probed: %llu, wrongly-found(system-FP): %llu\n",
           (unsigned long long)N, (unsigned long long)neg_found.load());
    printf("  resident SSTs during measurement: %llu (L0=%s)\n",
           (unsigned long long)total_sst, nl0.c_str());
    printf("  bloom: useful(true-neg checks)=%llu full-positive=%llu true-positive=%llu false-positive=%llu\n",
           (unsigned long long)useful, (unsigned long long)fullpos,
           (unsigned long long)truepos, (unsigned long long)falsepos);
    printf("  mean bloom FALSE-POSITIVES per negative key = %.6f  (wasted block reads/negative)\n",
           N ? (double)falsepos / (double)N : 0.0);
    printf("  per-filter bloom FP rate = %.6f%%  (falsepos / (useful+fullpos))\n",
           (useful + fullpos) ? 100.0 * (double)falsepos / (double)(useful + fullpos) : 0.0);
    printf("  aggregate: fraction of negatives hitting >=1 bloom FP ~ %.4f%%  (approx = mean, since FP<<1)\n",
           N ? 100.0 * (double)falsepos / (double)N : 0.0);

    // Bits/key for the sweep. routing = filters+indexes RAM; whole-DB = total
    // on-disk SST bytes (data + embedded filters + indexes), symmetric with
    // axiom's all-files disk footprint. Normalize by live (unique) keys.
    uint64_t table_readers_mem = 0, total_sst_bytes = 0;
    db->GetAggregatedIntProperty(DB::Properties::kEstimateTableReadersMem, &table_readers_mem);
    db->GetIntProperty(DB::Properties::kTotalSstFilesSize, &total_sst_bytes);
    const uint64_t live_keys = live.load();
    const double routing_bpk = live_keys ? 8.0 * (double)table_readers_mem / (double)live_keys : 0.0;
    const double wholedb_bpk = live_keys ? 8.0 * (double)total_sst_bytes / (double)live_keys : 0.0;
    // Physical KV count across all SSTs (space-amplified, like axiom's entries):
    // the per-entry denominator that factors out duplication.
    // Break out the FILTER bytes (bloom) from the INDEX bytes (block index).
    // Only the bloom is rocks' "filter"; the block index is a separate structure
    // (analogous to axiom's fences), excluded from the filter-only comparison.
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
    const double pe = phys_entries ? (double)phys_entries : 1.0;
    const double routing_bpe = 8.0 * (double)table_readers_mem / pe;
    const double wholedb_bpe = 8.0 * (double)total_sst_bytes / pe;
    const double filter_bpe = 8.0 * (double)filter_bytes / pe;  // bloom only
    const double index_bpe  = 8.0 * (double)index_bytes / pe;
    // FPR (fraction of negatives with >=1 bloom FP) approximated by the mean,
    // which is what we plot against axiom's mean spurious candidates/negative.
    const double mean_fp = N ? (double)falsepos / (double)N : 0.0;
    printf("  phys_entries=%llu (space-amp %.3f)\n",
           (unsigned long long)phys_entries,
           live_keys ? (double)phys_entries / (double)live_keys : 0.0);
    printf("  SWEEP bloom_bits=%.1f filter_bpe=%.4f index_bpe=%.4f routing_bpe=%.4f wholedb_bpe=%.4f "
           "routing_bpk=%.4f wholedb_bpk=%.4f fpr_churn_pct=%.4f mean_fp_per_neg=%.6f\n",
           bloom_bits, filter_bpe, index_bpe, routing_bpe, wholedb_bpe,
           routing_bpk, wholedb_bpk, 100.0 * mean_fp, mean_fp);

    delete db;
    DestroyDB(dbdir, Options());
    return 0;
}
