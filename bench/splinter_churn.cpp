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
#include <fcntl.h>
#include <random>
#include <string>
#include <thread>
#include <vector>

static std::atomic<uint64_t> g_reads{0}, g_writes{0}, g_read_hits{0};
static std::atomic<uint64_t> g_probe_queries{0}, g_probe_query_fp{0};
static std::atomic<uint64_t> g_probe_false_candidates{0}, g_probe_maplet_checks{0};
static std::atomic<uint64_t> g_probe_branch_lookups{0};
static std::atomic<uint64_t> g_probe_unfiltered_lookups{0};
static std::atomic<uint64_t> g_probe_unfiltered_misses{0};
static std::atomic<uint64_t> g_probe_false_by_height[16];
static std::atomic<uint64_t> g_probe_maplets_by_height[16];
static std::atomic<bool> g_stop{false};

static uint64_t splitmix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Match the stored keys' full-range prefix distribution while guaranteeing
// absence through an out-of-range big-endian suffix.
static void make_absent_key(char (&out)[24], uint64_t absent_idx, uint64_t seed) {
    const uint64_t a = splitmix64(absent_idx ^ seed);
    const uint64_t b = splitmix64(a);
    for (int j = 0; j < 8; ++j) {
        out[j] = (char)((a >> (8 * (7 - j))) & 0xFF);
        out[8 + j] = (char)((b >> (8 * (7 - j))) & 0xFF);
        out[16 + j] = (char)((absent_idx >> (8 * (7 - j))) & 0xFF);
    }
}

static void validate_diagnostics(const splinterdb_lookup_diagnostics &diag) {
    if (diag.unfiltered_branch_misses > diag.unfiltered_branch_lookups ||
        diag.unfiltered_branch_lookups > diag.branch_lookups ||
        diag.false_branch_candidates >
            diag.branch_lookups - diag.unfiltered_branch_lookups) {
        std::fprintf(stderr,
                     "invalid lookup diagnostics: false=%llu branches=%llu "
                     "unfiltered=%llu unfiltered_misses=%llu\n",
                     (unsigned long long)diag.false_branch_candidates,
                     (unsigned long long)diag.branch_lookups,
                     (unsigned long long)diag.unfiltered_branch_lookups,
                     (unsigned long long)diag.unfiltered_branch_misses);
        std::abort();
    }
}

int main(int argc, char **argv) {
    std::string dbfile = "/root/axiom-cpp/build/splinter-churn.db";
    uint64_t load_n = 100000000, churn_ops = 100000000;
    int wthreads = 8, rthreads = 16, report_s = 1;
    uint64_t cache_mb = 64;          // small by default: reads must reach the device
    uint64_t disk_gb = 64;           // must exceed the dataset plus space amplification
    uint64_t page_kb = 4;            // axiom reads 4096-byte pages; match the read unit
    uint64_t extent_kb = 128, memtable_mb = 24, fanout = 8;
    uint64_t io_qd = 256, filter_hash_bits = 26;
    uint64_t prefetch_mb = 0;
    uint64_t seed = 42;
    int direct = 1, use_log = 1;
    uint64_t memtable_bg = 0, normal_bg = 0;
    uint64_t checkpoint_mb = 1024, queue_scale = 100;
    uint64_t probe_every = 64, settled_probes = 1000000;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto nx = [&]() { return std::string(argv[++i]); };
        if (a == "--db") dbfile = nx();
        else if (a == "--load") load_n = std::stoull(nx());
        else if (a == "--churn-ops" || a == "--churn") churn_ops = std::stoull(nx());
        else if (a == "--write-threads" || a == "--writers") wthreads = std::stoi(nx());
        else if (a == "--read-threads" || a == "--readers") rthreads = std::stoi(nx());
        else if (a == "--cache-mb") cache_mb = std::stoull(nx());
        else if (a == "--disk-gb") disk_gb = std::stoull(nx());
        else if (a == "--page-kb") page_kb = std::stoull(nx());
        else if (a == "--extent-kb") extent_kb = std::stoull(nx());
        else if (a == "--memtable-mb") memtable_mb = std::stoull(nx());
        else if (a == "--fanout") fanout = std::stoull(nx());
        else if (a == "--io-qd") io_qd = std::stoull(nx());
        else if (a == "--filter-hash-bits") filter_hash_bits = std::stoull(nx());
        else if (a == "--prefetch-mb") prefetch_mb = std::stoull(nx());
        else if (a == "--direct") direct = std::stoi(nx());
        else if (a == "--use-log") use_log = std::stoi(nx());
        else if (a == "--memtable-bg") memtable_bg = std::stoull(nx());
        else if (a == "--normal-bg") normal_bg = std::stoull(nx());
        else if (a == "--checkpoint-mb") checkpoint_mb = std::stoull(nx());
        else if (a == "--queue-scale") queue_scale = std::stoull(nx());
        else if (a == "--seed") seed = std::stoull(nx());
        else if (a == "--report-every-s") report_s = std::stoi(nx());
        else if (a == "--probe-every") probe_every = std::stoull(nx());
        else if (a == "--settled-probes") settled_probes = std::stoull(nx());
        else {
            std::fprintf(stderr, "unknown option: %s\n", a.c_str());
            return 2;
        }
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
    cfg.extent_size = extent_kb << 10;
    cfg.data_cfg    = &data_cfg;
    cfg.memtable_capacity = memtable_mb << 20;
    cfg.fanout = fanout;
    cfg.io_async_queue_depth = io_qd;
    cfg.filter_hash_size = filter_hash_bits;
    if (prefetch_mb != 0) cfg.prefetch_budget = prefetch_mb << 20;
    cfg.use_log     = use_log;
    cfg.checkpoint_log_size_bytes = checkpoint_mb << 20;
    cfg.num_memtable_bg_threads = memtable_bg;
    cfg.num_normal_bg_threads = normal_bg;
    cfg.queue_scale_percent = queue_scale;
    cfg.use_stats = 1;
#ifdef O_DIRECT
    if (direct) cfg.io_flags = O_DIRECT | O_RDWR | O_CREAT;
#endif

    splinterdb *kvs = nullptr;
    if (splinterdb_create(&cfg, &kvs) != 0) {
        std::fprintf(stderr, "splinterdb_create failed (file=%s cache=%lluMB disk=%lluGB)\n",
                     dbfile.c_str(), (unsigned long long)cache_mb, (unsigned long long)disk_gb);
        return 1;
    }

    // Match axiom's timed workload rather than charging SplinterDB for trace
    // generation. Axiom materializes its fixed-keyspace key arena before t0;
    // TurtleKV mmaps a pre-recorded YCSB trace for the same reason.
    std::vector<char> keys(load_n * 24);
    {
        std::mt19937_64 key_rng(seed ^ 0x9E3779B97F4A7C15ULL);
        for (uint64_t idx = 0; idx < load_n; ++idx) {
            char *k = keys.data() + idx * 24;
            for (int j = 0; j < 16; ++j) k[j] = (char)(key_rng() & 0xFF);
            for (int j = 0; j < 8; ++j)
                k[16 + j] = (char)((idx >> (8 * (7 - j))) & 0xFF);
        }
    }

    const auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };

    std::thread reporter([&] {
        uint64_t pw = 0, pr = 0, pp = 0, pq = 0, pfc = 0;
        while (!g_stop.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::seconds(report_s));
            uint64_t w = g_writes.load(), r = g_reads.load();
            std::printf("  [%.3f s] w/s=%llu r/s=%llu\n", elapsed(),
                        (unsigned long long)((w - pw) / report_s),
                        (unsigned long long)((r - pr) / report_s));
            const uint64_t np = g_probe_queries.load();
            const uint64_t nq = g_probe_query_fp.load();
            const uint64_t nf = g_probe_false_candidates.load();
            if (np != pp) {
                std::printf("  FPR_WINDOW probes=%llu query_fpr=%.6f mean_false=%.6f\n",
                            (unsigned long long)(np - pp),
                            double(nq - pq) / double(np - pp),
                            double(nf - pfc) / double(np - pp));
            }
            std::fflush(stdout);
            pw = w; pr = r;
            pp = np; pq = nq; pfc = nf;
        }
    });

    auto writer = [&](uint64_t begin, uint64_t end, uint64_t stride, bool overwrite) {
        char v[128];
        std::mt19937_64 pick(seed * 31 + begin);
        std::mt19937_64 value_rng(
            seed * 6364136223846793005ULL + 1442695040888963407ULL + begin);
        for (uint64_t i = begin; i < end; i += stride) {
            const uint64_t idx = overwrite ? (pick() % load_n) : i;
            const int vl = 16 + (int)(value_rng() % 113);
            for (int j = 0; j < vl; ++j) v[j] = (char)(value_rng() & 0xFF);
            slice key = slice_create(24, keys.data() + idx * 24);
            slice val = slice_create((size_t)vl, v);
            if (splinterdb_insert(kvs, key, val, nullptr) != 0) {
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
    const double load_done_s = elapsed();
    std::printf("  [%.3f s] load done (%llu keys, %d writer(s), avg %.0f puts/s)\n",
                load_done_s, (unsigned long long)load_n, wthreads,
                load_n / load_done_s);
    std::fflush(stdout);

    // ---- readers --------------------------------------------------------------------
    std::vector<std::thread> rd;
    for (int t = 0; t < rthreads; t++) {
        rd.emplace_back([&, t] {
            std::mt19937_64 r(seed * 977 + t);
            char buf[256];
            splinterdb_lookup_result res;
            splinterdb_lookup_result_init(
                kvs, &res, SPLINTERDB_LOOKUP_VALUE, sizeof(buf), buf);
            char probe_buf[256];
            splinterdb_lookup_result probe_res;
            splinterdb_lookup_result_init(
                kvs, &probe_res, SPLINTERDB_LOOKUP_VALUE,
                sizeof(probe_buf), probe_buf);
            uint64_t local_reads = 0;
            while (!g_stop.load(std::memory_order_relaxed)) {
                const uint64_t idx = r() % load_n;
                slice key = slice_create(24, keys.data() + idx * 24);
                if (splinterdb_lookup(kvs, key, &res) == 0 &&
                    splinterdb_lookup_found(&res)) {
                    g_read_hits.fetch_add(1, std::memory_order_relaxed);
                }
                g_reads.fetch_add(1, std::memory_order_relaxed);
                local_reads++;
                if (probe_every != 0 && local_reads % probe_every == 0) {
                    char absent[24];
                    const uint64_t absent_idx = load_n +
                        (uint64_t(t) << 52) + local_reads / probe_every;
                    make_absent_key(absent, absent_idx, seed);
                    splinterdb_lookup_diagnostics diag{};
                    const int prc = splinterdb_lookup_with_diagnostics(
                        kvs, slice_create(24, absent), &probe_res, &diag);
                    if (prc != 0 || splinterdb_lookup_found(&probe_res)) {
                        std::fprintf(stderr, "probe failure rc=%d found=%d\n",
                                     prc, (int)splinterdb_lookup_found(&probe_res));
                        std::abort();
                    }
                    validate_diagnostics(diag);
                    g_probe_queries.fetch_add(1, std::memory_order_relaxed);
                    if (diag.false_branch_candidates != 0)
                        g_probe_query_fp.fetch_add(1, std::memory_order_relaxed);
                    g_probe_false_candidates.fetch_add(
                        diag.false_branch_candidates, std::memory_order_relaxed);
                    g_probe_maplet_checks.fetch_add(
                        diag.maplet_lookups, std::memory_order_relaxed);
                    g_probe_branch_lookups.fetch_add(
                        diag.branch_lookups, std::memory_order_relaxed);
                    g_probe_unfiltered_lookups.fetch_add(
                        diag.unfiltered_branch_lookups, std::memory_order_relaxed);
                    g_probe_unfiltered_misses.fetch_add(
                        diag.unfiltered_branch_misses, std::memory_order_relaxed);
                    for (int h = 0; h < 16; ++h) {
                        g_probe_false_by_height[h].fetch_add(
                            diag.false_candidates_by_height[h],
                            std::memory_order_relaxed);
                        g_probe_maplets_by_height[h].fetch_add(
                            diag.maplet_lookups_by_height[h],
                            std::memory_order_relaxed);
                    }
                }
            }
            splinterdb_lookup_result_deinit(&res);
            splinterdb_lookup_result_deinit(&probe_res);
        });
    }

    // ---- churn: pure overwrite over the fixed keyspace -------------------------------
    const double churn_start_s = elapsed();
    const uint64_t churn_start_reads = g_reads.load(std::memory_order_relaxed);
    {
        std::vector<std::thread> th;
        for (int t = 0; t < wthreads; t++)
            th.emplace_back(writer, (uint64_t)t, churn_ops, (uint64_t)wthreads, true);
        for (auto &x : th) x.join();
    }
    const double churn_done_s = elapsed();
    const double churn_s = churn_done_s - churn_start_s;
    const uint64_t churn_reads =
        g_reads.load(std::memory_order_relaxed) - churn_start_reads;
    std::printf("  [%.3f s] churn done (%llu ops in %.3f s, avg %.0f puts/s, "
                "%llu reads, avg %.0f gets/s)\n",
                churn_done_s, (unsigned long long)churn_ops, churn_s,
                churn_ops / churn_s, (unsigned long long)churn_reads,
                churn_reads / churn_s);
    std::fflush(stdout);

    g_stop.store(true);
    for (auto &x : rd) x.join();
    reporter.join();

    const double wall = elapsed();
    std::printf("CONFIG load=%llu churn_ops=%llu writers=%d readers=%d "
                "cache_mb=%llu disk_gb=%llu page_kb=%llu direct=%d use_log=%d "
                "checkpoint_mb=%llu memtable_bg=%llu normal_bg=%llu queue_scale=%llu\n",
                (unsigned long long)load_n, (unsigned long long)churn_ops,
                wthreads, rthreads,
                (unsigned long long)cache_mb, (unsigned long long)disk_gb,
                (unsigned long long)page_kb, direct, use_log,
                (unsigned long long)checkpoint_mb,
                (unsigned long long)memtable_bg, (unsigned long long)normal_bg,
                (unsigned long long)queue_scale);
    std::printf("TUNING extent_kb=%llu memtable_mb=%llu fanout=%llu io_qd=%llu "
                "filter_hash_bits=%llu prefetch_mb=%llu\n",
                (unsigned long long)extent_kb, (unsigned long long)memtable_mb,
                (unsigned long long)fanout, (unsigned long long)io_qd,
                (unsigned long long)filter_hash_bits,
                (unsigned long long)prefetch_mb);
    std::printf("RESULT reads=%llu read_hits=%llu writes=%llu wall=%.1fs\n",
                (unsigned long long)g_reads.load(), (unsigned long long)g_read_hits.load(),
                (unsigned long long)g_writes.load(), wall);
    std::fflush(stdout);
    // Exact live-tree allocation traversal. "maplet" is SplinterDB's routing
    // filter and is the closest analogue to Rocks filters / Axiom TRLMap;
    // trunk is routing metadata, while branch is key/value storage. Keep this
    // after workload threads join so the snapshot is stable and its cost is
    // excluded from load/churn throughput, but explicitly time it.
    const double checkpoint_start_s = elapsed();
    const int checkpoint_rc = splinterdb_checkpoint(kvs);
    const double checkpoint_done_s = elapsed();
    std::printf("FINAL_CHECKPOINT rc=%d duration=%.3fs\n", checkpoint_rc,
                checkpoint_done_s - checkpoint_start_s);
    const uint64_t live_p = g_probe_queries.load();
    const uint64_t live_qfp = g_probe_query_fp.load();
    const uint64_t live_fc = g_probe_false_candidates.load();
    const uint64_t live_mc = g_probe_maplet_checks.load();
    const uint64_t live_bl = g_probe_branch_lookups.load();
    const uint64_t live_ul = g_probe_unfiltered_lookups.load();
    const uint64_t live_um = g_probe_unfiltered_misses.load();
    std::printf("FPR_LIVE probes=%llu query_fp=%llu false_candidates=%llu "
                "maplet_checks=%llu branch_lookups=%llu unfiltered_lookups=%llu "
                "unfiltered_misses=%llu query_fpr=%.9f "
                "mean_false=%.9f false_per_maplet=%.9f\n",
                (unsigned long long)live_p, (unsigned long long)live_qfp,
                (unsigned long long)live_fc, (unsigned long long)live_mc,
                (unsigned long long)live_bl,
                (unsigned long long)live_ul, (unsigned long long)live_um,
                live_p ? double(live_qfp) / live_p : 0.0,
                live_p ? double(live_fc) / live_p : 0.0,
                live_mc ? double(live_fc) / live_mc : 0.0);
    for (int h = 0; h < 16; ++h) {
        const uint64_t mc = g_probe_maplets_by_height[h].load();
        const uint64_t fc = g_probe_false_by_height[h].load();
        if (mc || fc)
            std::printf("FPR_LIVE_HEIGHT h=%d maplet_checks=%llu false_candidates=%llu rate=%.9f\n",
                        h, (unsigned long long)mc, (unsigned long long)fc,
                        mc ? double(fc) / mc : 0.0);
    }

    uint64_t settled_qfp = 0, settled_fc = 0, settled_mc = 0, settled_bl = 0;
    uint64_t settled_ul = 0, settled_um = 0;
    uint64_t settled_fc_h[16] = {}, settled_mc_h[16] = {};
    char settled_buf[256];
    splinterdb_lookup_result settled_res;
    splinterdb_lookup_result_init(kvs, &settled_res, SPLINTERDB_LOOKUP_VALUE,
                                  sizeof(settled_buf), settled_buf);
    const double settled_probe_start = elapsed();
    for (uint64_t i = 0; i < settled_probes; ++i) {
        char absent[24];
        const uint64_t absent_idx = load_n + i + (1ULL << 62);
        make_absent_key(absent, absent_idx, seed);
        splinterdb_lookup_diagnostics diag{};
        const int prc = splinterdb_lookup_with_diagnostics(
            kvs, slice_create(24, absent), &settled_res, &diag);
        if (prc != 0 || splinterdb_lookup_found(&settled_res)) std::abort();
        validate_diagnostics(diag);
        settled_qfp += diag.false_branch_candidates != 0;
        settled_fc += diag.false_branch_candidates;
        settled_mc += diag.maplet_lookups;
        settled_bl += diag.branch_lookups;
        settled_ul += diag.unfiltered_branch_lookups;
        settled_um += diag.unfiltered_branch_misses;
        for (int h = 0; h < 16; ++h) {
            settled_fc_h[h] += diag.false_candidates_by_height[h];
            settled_mc_h[h] += diag.maplet_lookups_by_height[h];
        }
    }
    splinterdb_lookup_result_deinit(&settled_res);
    std::printf("FPR_SETTLED probes=%llu query_fp=%llu false_candidates=%llu "
                "maplet_checks=%llu branch_lookups=%llu unfiltered_lookups=%llu "
                "unfiltered_misses=%llu query_fpr=%.9f "
                "mean_false=%.9f false_per_maplet=%.9f duration=%.3fs\n",
                (unsigned long long)settled_probes,
                (unsigned long long)settled_qfp, (unsigned long long)settled_fc,
                (unsigned long long)settled_mc, (unsigned long long)settled_bl,
                (unsigned long long)settled_ul, (unsigned long long)settled_um,
                settled_probes ? double(settled_qfp) / settled_probes : 0.0,
                settled_probes ? double(settled_fc) / settled_probes : 0.0,
                settled_mc ? double(settled_fc) / settled_mc : 0.0,
                elapsed() - settled_probe_start);
    for (int h = 0; h < 16; ++h)
        if (settled_mc_h[h] || settled_fc_h[h])
            std::printf("FPR_SETTLED_HEIGHT h=%d maplet_checks=%llu false_candidates=%llu rate=%.9f\n",
                        h, (unsigned long long)settled_mc_h[h],
                        (unsigned long long)settled_fc_h[h],
                        settled_mc_h[h] ? double(settled_fc_h[h]) / settled_mc_h[h] : 0.0);
    const double space_start_s = elapsed();
    splinterdb_space_use space{};
    const int space_rc = splinterdb_stats_space_use(kvs, &space);
    const double space_done_s = elapsed();
    uint64_t trunk_bytes = 0, maplet_bytes = 0, branch_bytes = 0;
    for (uint64_t h = 0; h < space.height; ++h) {
        trunk_bytes += space.trunk_bytes[h];
        maplet_bytes += space.maplet_bytes[h];
        branch_bytes += space.branch_bytes[h];
        std::printf("SPACE_HEIGHT h=%llu trunk_bytes=%llu maplet_bytes=%llu branch_bytes=%llu\n",
                    (unsigned long long)h,
                    (unsigned long long)space.trunk_bytes[h],
                    (unsigned long long)space.maplet_bytes[h],
                    (unsigned long long)space.branch_bytes[h]);
    }
    const double denom = load_n ? static_cast<double>(load_n) : 1.0;
    std::printf("SPACE rc=%d duration=%.3fs live_entries=%llu trunk_bytes=%llu "
                "maplet_bytes=%llu branch_bytes=%llu trunk_bpe=%.6f "
                "maplet_bpe=%.6f routing_bpe=%.6f branch_bpe=%.6f\n",
                space_rc, space_done_s - space_start_s,
                (unsigned long long)load_n,
                (unsigned long long)trunk_bytes,
                (unsigned long long)maplet_bytes,
                (unsigned long long)branch_bytes,
                8.0 * trunk_bytes / denom, 8.0 * maplet_bytes / denom,
                8.0 * (trunk_bytes + maplet_bytes) / denom,
                8.0 * branch_bytes / denom);
    std::fflush(stdout);
    const double close_start_s = elapsed();
    splinterdb_close(&kvs);
    const double closed_s = elapsed();
    std::printf("CLOSE duration=%.3fs settled_wall=%.3fs settled_writes_per_s=%.0f\n",
                closed_s - close_start_s, closed_s,
                (load_n + churn_ops) / closed_s);
    std::fflush(stdout);
    return 0;
}
