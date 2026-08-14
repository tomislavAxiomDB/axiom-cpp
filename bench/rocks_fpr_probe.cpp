// Measure whole-tree Bloom false positives on an existing RocksDB database.
// The database is opened read-only and its persisted options are loaded, so
// the probe neither rebuilds nor changes the settled tree being measured.
#include <rocksdb/convenience.h>
#include <rocksdb/db.h>
#include <rocksdb/perf_context.h>
#include <rocksdb/perf_level.h>
#include <rocksdb/statistics.h>
#include <rocksdb/utilities/options_util.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace rocksdb;

int main(int argc, char** argv) {
    std::string dbdir = "/root/axiom-cpp/build/rocks-churn";
    uint64_t probes = 1000000;
    uint64_t seed = 42;
    int threads = 24;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--db") dbdir = argv[++i];
        else if (a == "--probes") probes = std::stoull(argv[++i]);
        else if (a == "--threads") threads = std::stoi(argv[++i]);
        else if (a == "--seed") seed = std::stoull(argv[++i]);
        else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            return 2;
        }
    }

    ConfigOptions config;
    config.ignore_unknown_options = false;
    DBOptions dbo;
    std::vector<ColumnFamilyDescriptor> cfds;
    Status s = LoadLatestOptions(config, dbdir, &dbo, &cfds);
    if (!s.ok()) {
        std::fprintf(stderr, "LoadLatestOptions: %s\n", s.ToString().c_str());
        return 1;
    }
    dbo.statistics = CreateDBStatistics();
    dbo.statistics->set_stats_level(StatsLevel::kExceptHistogramOrTimers);

    DB* db = nullptr;
    std::vector<ColumnFamilyHandle*> handles;
    s = DB::OpenForReadOnly(dbo, dbdir, cfds, &handles, &db, false);
    if (!s.ok()) {
        std::fprintf(stderr, "OpenForReadOnly: %s\n", s.ToString().c_str());
        return 1;
    }

    std::atomic<uint64_t> queries{0}, found{0}, queries_with_fp{0};
    std::atomic<uint64_t> fp_checks{0}, negative_checks{0};
    std::vector<std::thread> workers;
    for (int tid = 0; tid < threads; ++tid) {
        workers.emplace_back([&, tid] {
            SetPerfLevel(PerfLevel::kEnableCount);
            PerfContext* pc = get_perf_context();
            ReadOptions ro;
            std::string value;
            for (uint64_t n = tid; n < probes; n += static_cast<uint64_t>(threads)) {
                // The measured workload only inserted counter suffixes [0, 100M).
                // Starting at 2^63 makes every 8-byte suffix provably disjoint.
                const uint64_t idx = (1ULL << 63) + n;
                std::mt19937_64 r(seed ^ (idx * 0x9E3779B97F4A7C15ULL));
                std::string key(24, '\0');
                for (int j = 0; j < 16; ++j) key[j] = static_cast<char>(r() & 0xff);
                for (int j = 0; j < 8; ++j)
                    key[16 + j] = static_cast<char>((idx >> (8 * (7 - j))) & 0xff);

                pc->Reset();
                const Status g = db->Get(ro, key, &value);
                const uint64_t hits = pc->bloom_sst_hit_count;
                const uint64_t misses = pc->bloom_sst_miss_count;
                queries.fetch_add(1, std::memory_order_relaxed);
                if (!g.IsNotFound()) found.fetch_add(1, std::memory_order_relaxed);
                if (hits != 0) queries_with_fp.fetch_add(1, std::memory_order_relaxed);
                fp_checks.fetch_add(hits, std::memory_order_relaxed);
                negative_checks.fetch_add(hits + misses, std::memory_order_relaxed);
            }
        });
    }
    for (auto& worker : workers) worker.join();

    const uint64_t q = queries.load();
    const uint64_t qfp = queries_with_fp.load();
    const uint64_t fp = fp_checks.load();
    const uint64_t checks = negative_checks.load();
    const uint64_t useful = dbo.statistics->getTickerCount(BLOOM_FILTER_USEFUL);
    const uint64_t fullpos = dbo.statistics->getTickerCount(BLOOM_FILTER_FULL_POSITIVE);
    const uint64_t truepos = dbo.statistics->getTickerCount(BLOOM_FILTER_FULL_TRUE_POSITIVE);
    const uint64_t ticker_fp = fullpos >= truepos ? fullpos - truepos : 0;

    std::printf("ROCKS_FPR probes=%llu wrongly_found=%llu queries_with_fp=%llu "
                "global_fpr_pct=%.6f fp_checks=%llu mean_fp_per_query=%.6f "
                "negative_checks=%llu per_check_fpr_pct=%.6f\n",
                (unsigned long long)q, (unsigned long long)found.load(),
                (unsigned long long)qfp, q ? 100.0 * qfp / q : 0.0,
                (unsigned long long)fp, q ? static_cast<double>(fp) / q : 0.0,
                (unsigned long long)checks, checks ? 100.0 * fp / checks : 0.0);
    std::printf("ROCKS_FPR_CROSSCHECK useful=%llu full_positive=%llu true_positive=%llu "
                "false_positive=%llu perf_false_positive=%llu\n",
                (unsigned long long)useful, (unsigned long long)fullpos,
                (unsigned long long)truepos, (unsigned long long)ticker_fp,
                (unsigned long long)fp);

    for (auto* h : handles) db->DestroyColumnFamilyHandle(h);
    delete db;
    return found.load() == 0 && ticker_fp == fp ? 0 : 3;
}
