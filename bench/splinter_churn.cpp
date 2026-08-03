// SplinterDB head-to-head harness, matched to axiom's --test-churn and to bench/rocks_churn.
//
// WHY SPLINTERDB. RocksDB is the incumbent; SplinterDB (VMware Research, USENIX ATC'20,
// "Closing the Bandwidth Gap for NVMe Key-Value Stores") is the research system aimed at
// exactly the question this session has been about. Its STBe-tree is designed to sustain
// high write throughput WITHOUT the read collapse we measured across seven RocksDB configs
// (writes 176k->427k as reads fell 44k->7.5k). If any third system sits off RocksDB's
// frontier, it is this one -- which makes it the sharpest available test of whether axiom's
// position is genuinely unusual or just better tuning.
//
// MATCHED, IDENTICALLY TO THE ROCKSDB HARNESS:
//   * Records: FIXED 24-byte key (16 random bytes + 8-byte big-endian index) and a value
//     length drawn uniformly from [16,128], mean record 96 bytes. Byte-for-byte the same as
//     axiom (src/main.cpp:4026 make_key, :4039 do_put) and as rocks_churn.
//   * Key generation is a PURE FUNCTION OF THE INDEX, so readers can reconstruct any key.
//     The obvious alternative -- one RNG per thread advanced across its keys -- makes a key
//     depend on how many the thread produced first, every Get misses, and the benchmark
//     silently measures filter rejection instead of reads.
//   * Workload: load N, then N overwrites over a FIXED keyspace on 8 writers, with 8 readers
//     doing random point lookups throughout, 1s windows.
//   * Ordering: default_data_config_init gives memcmp lexicographic order, the same byte
//     ordering RocksDB's default comparator and axiom both use.
//
// THE CACHE IS THE ONE AXIS THAT MUST STAY HONEST. This dataset is 9.6 GB against ~76 GB of
// RAM. SplinterDB manages its own page cache (cache_size), so a large one serves every
// lookup from memory exactly as RocksDB's 4GB block cache did -- measured there at 365,613
// get/s, essentially none of it from the device. --cache-mb defaults small and --direct
// requests O_DIRECT, mirroring the discipline applied to RocksDB. A large-cache arm is
// legitimate as a "what would you deploy" data point but is NOT an engine comparison.
#include <splinterdb/splinterdb.h>
#include <splinterdb/default_data_config.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

static std::atomic<uint64_t> g_reads{0}, g_writes{0}, g_read_hits{0};
static std::atomic<bool> g_stop{false};

int main(int argc, char **argv) {
    std::string dbfile = "/root/axiom-cpp/build/splinter-churn.db";
    uint64_t load_n = 100000000, churn_ops = 100000000;
    int wthreads = 8, rthreads = 8, report_s = 1;
    uint64_t cache_mb = 64;          // small by default: reads must reach the device
    uint64_t disk_gb = 64;           // must exceed the dataset plus space amplification
    uint64_t page_kb = 4;            // axiom reads 4096-byte pages; match the read unit
    uint64_t seed = 42;
    int direct = 1;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto nx = [&]() { return std::string(argv[++i]); };
        if (a == "--db") dbfile = nx();
        else if (a == "--load") load_n = std::stoull(nx());
        else if (a == "--churn-ops") churn_ops = std::stoull(nx());
        else if (a == "--write-threads") wthreads = std::stoi(nx());
        else if (a == "--read-threads") rthreads = std::stoi(nx());
        else if (a == "--cache-mb") cache_mb = std::stoull(nx());
        else if (a == "--disk-gb") disk_gb = std::stoull(nx());
        else if (a == "--page-kb") page_kb = std::stoull(nx());
        else if (a == "--direct") direct = std::stoi(nx());
        else if (a == "--seed") seed = std::stoull(nx());
        else if (a == "--report-every-s") report_s = std::stoi(nx());
    }

    std::remove(dbfile.c_str());

    data_config data_cfg;
    default_data_config_init(&data_cfg);

    splinterdb_config cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.filename    = dbfile.c_str();
    cfg.cache_size  = cache_mb << 20;
    cfg.disk_size   = disk_gb << 30;
    cfg.page_size   = page_kb << 10;
    cfg.extent_size = 128 * 1024;
    cfg.data_cfg    = &data_cfg;
#ifdef O_DIRECT
    if (direct) cfg.io_flags = O_DIRECT | O_RDWR | O_CREAT;
#endif

    splinterdb *kvs = nullptr;
    if (splinterdb_create(&cfg, &kvs) != 0) {
        std::fprintf(stderr, "splinterdb_create failed (file=%s cache=%lluMB disk=%lluGB)\n",
                     dbfile.c_str(), (unsigned long long)cache_mb, (unsigned long long)disk_gb);
        return 1;
    }

    // Identical generator to rocks_churn and axiom. See the header note on purity.
    auto make_kv = [&](uint64_t idx, char *k, char *v, int &vl) {
        std::mt19937_64 r(seed ^ (idx * 0x9E3779B97F4A7C15ULL));
        const int kl = 24;
        vl = 16 + (int)(r() % 113);   // [16,128] inclusive, mean 72 -> 96-byte mean record
        for (int j = 0; j < kl - 8; j++) k[j] = (char)(r() & 0xFF);
        for (int j = 0; j < 8; j++) k[kl - 8 + j] = (char)((idx >> (8 * (7 - j))) & 0xFF);
        for (int j = 0; j < vl; j++) v[j] = (char)(r() & 0xFF);
    };

    const auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };

    std::thread reporter([&] {
        uint64_t pw = 0, pr = 0;
        while (!g_stop.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::seconds(report_s));
            uint64_t w = g_writes.load(), r = g_reads.load();
            std::printf("  [%.3f s] w/s=%llu r/s=%llu\n", elapsed(),
                        (unsigned long long)((w - pw) / report_s),
                        (unsigned long long)((r - pr) / report_s));
            std::fflush(stdout);
            pw = w; pr = r;
        }
    });

    auto writer = [&](uint64_t begin, uint64_t end, uint64_t stride, bool overwrite) {
        char k[24], v[160];
        int vl = 0;
        std::mt19937_64 pick(seed * 31 + begin);
        for (uint64_t i = begin; i < end; i += stride) {
            const uint64_t idx = overwrite ? (pick() % load_n) : i;
            make_kv(idx, k, v, vl);
            slice key = slice_create(24, k);
            slice val = slice_create((size_t)vl, v);
            if (splinterdb_insert(kvs, key, val) != 0) {
                std::fprintf(stderr, "insert failed at idx %llu\n", (unsigned long long)idx);
                std::abort();
            }
            g_writes.fetch_add(1, std::memory_order_relaxed);
        }
    };

    // ---- load -----------------------------------------------------------------------
    {
        std::vector<std::thread> th;
        for (int t = 0; t < wthreads; t++)
            th.emplace_back(writer, (uint64_t)t, load_n, (uint64_t)wthreads, false);
        for (auto &x : th) x.join();
    }
    std::printf("  [%.3f s] load done\n", elapsed());
    std::fflush(stdout);

    // ---- readers --------------------------------------------------------------------
    std::vector<std::thread> rd;
    for (int t = 0; t < rthreads; t++) {
        rd.emplace_back([&, t] {
            std::mt19937_64 r(seed * 977 + t);
            char k[24], v[160], buf[256];
            int vl = 0;
            splinterdb_lookup_result res;
            splinterdb_lookup_result_init(kvs, &res, sizeof(buf), buf);
            while (!g_stop.load(std::memory_order_relaxed)) {
                const uint64_t idx = r() % load_n;
                make_kv(idx, k, v, vl);
                slice key = slice_create(24, k);
                if (splinterdb_lookup(kvs, key, &res) == 0 &&
                    splinterdb_lookup_found(&res)) {
                    g_read_hits.fetch_add(1, std::memory_order_relaxed);
                }
                g_reads.fetch_add(1, std::memory_order_relaxed);
            }
            splinterdb_lookup_result_deinit(&res);
        });
    }

    // ---- churn: pure overwrite over the fixed keyspace -------------------------------
    {
        std::vector<std::thread> th;
        for (int t = 0; t < wthreads; t++)
            th.emplace_back(writer, (uint64_t)t, churn_ops, (uint64_t)wthreads, true);
        for (auto &x : th) x.join();
    }
    std::printf("  [%.3f s] churn done\n", elapsed());
    std::fflush(stdout);

    g_stop.store(true);
    for (auto &x : rd) x.join();
    reporter.join();

    const double wall = elapsed();
    std::printf("CONFIG cache_mb=%llu disk_gb=%llu page_kb=%llu direct=%d\n",
                (unsigned long long)cache_mb, (unsigned long long)disk_gb,
                (unsigned long long)page_kb, direct);
    std::printf("RESULT reads=%llu read_hits=%llu writes=%llu wall=%.1fs\n",
                (unsigned long long)g_reads.load(), (unsigned long long)g_read_hits.load(),
                (unsigned long long)g_writes.load(), wall);
    std::fflush(stdout);
    splinterdb_close(&kvs);
    return 0;
}
