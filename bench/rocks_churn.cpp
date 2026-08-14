// RocksDB head-to-head harness, matched to axiom's --test-churn.
//
// WHY THIS EXISTS AND WHAT IT MUST CONTROL FOR. Two asymmetries would decide the result
// before any design difference showed up, so both are explicit knobs here:
//
//   1. PAGE CACHE. Keys are a fixed 24B and values are [16,128] (mean record 96B, matched
//      to axiom byte for byte), so 100M entries is ~9.6 GB raw against ~76 GB free on this
//      box -- the whole dataset fits in RAM several times over. With RocksDB's default
//      BUFFERED reads it therefore serves Gets at memory speed, while axiom reads O_DIRECT
//      from the device on every Get (the block cache is deliberately deferred). That
//      compares "in RAM" to "on disk", not two designs, and it is not a small effect:
//      measured today, buffered+4GB-cache RocksDB served 365,613 get/s against axiom's
//      29,491 -- 12.4x, essentially none of it from the device.
//      READS ARE THE ONE AXIS THAT MUST STAY MATCHED. --direct 1 pins RocksDB to axiom's
//      read discipline and an explicit --block-cache-mb overrides any preset, so "optimal"
//      can mean optimal WRITE tuning without smuggling a cache into the read comparison.
//
//   2. WAL FSYNC. axiom fsyncs the WAL every 5 ms. RocksDB with sync=false never fsyncs
//      and leans on OS writeback. Measured today: ~200 fsyncs/s costs roughly half of
//      foreground read throughput, and it reproduces to 0.4% across a 2x device swing. An
//      unmatched fsync policy would decide this benchmark on its own. --wal-fsync-ms runs
//      a background FlushWAL(true) at axiom's interval; 0 disables it (RocksDB default).
//
// WORKLOAD MIRRORS --test-churn: load N keys, then N churn ops (read-modify-write over a
// FIXED keyspace) on 8 writer threads, with 8 reader threads doing random Gets throughout,
// and 1s windows reporting r/s and w/s. Same key/value size distribution, same seed.
//
// TUNED, NOT OUT-OF-THE-BOX (the earlier docs/fpr_sweep work was deliberately stock):
// universal compaction to match axiom's size-tiering, a bloom sized to axiom's measured
// ~11.4 bits/entry routing cost, DATA COMPRESSION OFF because axiom does not compress data
// pages (see the --compress note below), and a background job count matching 8 flush + 2
// compaction threads.
#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/table.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/cache.h>
#include <rocksdb/statistics.h>
#include <rocksdb/table_properties.h>
#include <rocksdb/perf_context.h>
#include <rocksdb/perf_level.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace rocksdb;

static std::atomic<uint64_t> g_reads{0}, g_writes{0}, g_read_hits{0};
static std::atomic<bool> g_stop{false};
static std::atomic<uint64_t> g_fpr_probes{0}, g_fpr_queries_with_fp{0};
static std::atomic<uint64_t> g_fpr_fp_checks{0}, g_fpr_negative_checks{0};

int main(int argc, char** argv) {
    std::string dbdir = "/root/axiom-cpp/build/rocks-churn";
    uint64_t load_n = 100000000, churn_ops = 100000000;
    int wthreads = 8, rthreads = 8, bg_jobs = 10;
    int direct = 1, wal_fsync_ms = 5, block_cache_mb = 8, report_s = 1;
    double bloom_bits = 11.4;
    bool universal = true;
    // DATA COMPRESSION OFF BY DEFAULT, TO MATCH AXIOM. All three ZSTD_compress call
    // sites in axiom (src/flush.cpp:568, :819, src/compaction.cpp:222) compress
    // `sstable_trlmap_segment` -- the routing METADATA. Key/value data pages are never
    // compressed. The first version of this harness set kZSTD level 3 on RocksDB data
    // blocks and called that "matched"; it was a handicap. Values here are random bytes,
    // so zstd finds nothing to remove and RocksDB paid compression CPU on every block
    // write and decompression on every block read for no byte saving. --compress
    // re-enables it if we ever want to price compression itself.
    bool compress = false;
    // --ribbon: NewRibbonFilterPolicy instead of NewBloomFilterPolicy. Ribbon achieves the
    // SAME false-positive rate in roughly 25-30% fewer bits, so the argument is
    // "bloom-equivalent bits per key": --bloom-bits 11.4 --ribbon gives the FPR of an
    // 11.4-bit bloom while actually spending ~8 bits. Filter quality drives read
    // amplification directly, and reads are the axis this comparison turns on, so leaving
    // Ribbon untested was an unforced concession to us.
    bool ribbon = false;
    bool want_stats = false;   // --stats: collect bloom/ribbon FPR tickers (has a cost)
    // ---- DIRECT-IO AND WRITE-PATH TUNING, RESEARCHED RATHER THAN GUESSED ----------------
    // 1. compaction_readahead_size. With use_direct_io_for_flush_and_compaction the OS page
    //    cache is out of the path, so compaction's sequential reads must be batched by
    //    RocksDB itself; it forces 2MB if unset. But this box has max_sectors_kb=128 and
    //    RocksDB is 8.9.1, and the 8.6+ readahead rework interacts badly when the readahead
    //    exceeds the device's max_sectors_kb (Small Datum, Jan 2024: on a max_sectors_kb=128
    //    device throughput was best at 1MB and worst at 512KB/2MB). Default 1MB here, and
    //    sweepable, because leaving it at the implicit 2MB was a handicap I imposed by
    //    turning direct I/O on without tuning for it.
    // 2. writable_file_max_buffer_size. Direct writes need an aligned userspace buffer;
    //    the 1MB default throttles large compaction output writes.
    // 3. unordered_write. Documented 34-42% higher write throughput, up to 63-131% with
    //    relaxed ordering. It costs atomic multi-key reads and immutable snapshots and
    //    KEEPS read-your-own-write. This benchmark issues single-key Puts and single-key
    //    Gets with no batches, snapshots or transactions, so it gives up nothing we use --
    //    a fair tuning for this workload, not a cheat. Off unless asked, so the effect is
    //    attributable.
    size_t cra_kb = 1024;
    size_t wfbuf_mb = 8;
    bool unordered = false;
    // ---- WRITE-STALL / LEVEL-SHAPE TUNING, from the RocksDB Tuning Guide -----------------
    // Recommended for max write throughput on fast NVMe with leveled compaction:
    //   max_subcompactions 4                (was 2 -- parallelises a single compaction)
    //   min_write_buffer_number_to_merge 2  (was 1)
    //   max_write_buffer_number 5           (guide: 3-5)
    //   level0_file_num_compaction_trigger 8, slowdown 20, stop 30  (was OptimizeLevelStyle
    //     defaults of 4/20/36-ish) -- L0 saturation is the primary write-stall cause, and
    //     L0->L1 is single-threaded so it must be given room.
    //   target_file_size_base 64MB, max_bytes_for_level_base 512MB (guide: tfsb = mbflb/10,
    //     and L0 size ~ L1 size so L0->L1 stays cheap)
    // RAISING L0 TRIGGERS BUYS THROUGHPUT WITH TEMPORARY SPACE, so every arm using this
    // must be judged on space amplification too -- a config that simply defers compaction
    // posts better throughput while leaving unpaid work, which is how the 128KB-readahead
    // arm produced 2.64x space amp and a fake win.
    bool stalltune = false;
    // --no-block-cache: genuinely NO userspace block cache. Passing block_cache=nullptr does
    // NOT do this -- RocksDB silently substitutes a default 8MB LRU -- so the only way to
    // have none is no_block_cache=true. Direct I/O and the block cache are orthogonal:
    // use_direct_reads bypasses the OS PAGE cache, while the block cache is RocksDB's own
    // userspace cache of decompressed blocks and keeps working either way. At 8MB over a
    // 9.6GB dataset in 8KB blocks the hit rate should be ~0.08%, i.e. nothing -- but that is
    // a prediction, and this flag exists to test it rather than assert it.
    bool no_bcache = false;
    // --block-size-kb: the READ UNIT. With O_DIRECT and no useful cache, a point lookup must
    // fetch a whole block from the device to extract one ~96-byte record, so block size is a
    // direct multiplier on read bytes -- not the compaction-only knob I had treated it as.
    // axiom reads 4096-byte pages (ReadBucketPage: pread(fd, buf, 4096, ...)), so 4 is the
    // matched value; RocksDB's default is 4096 too, but OptimizeLevelStyleCompaction raises
    // it to 16K and Meta's benchmark script uses 8192. 0 = leave whatever the preset chose.
    size_t block_kb = 0;
    std::string preset = "matched";
    // Whether the caller NAMED these, so a preset can supply a default without silently
    // overriding an explicit choice. This exists because the read path is the one axis
    // that must stay matched: axiom reads O_DIRECT with no block cache, so a RocksDB arm
    // that reads from the page cache and a 4GB block cache is measuring RAM, not an
    // engine. "Optimal" must be allowed to mean optimal WRITES with a matched READ path.
    bool direct_explicit = false, bcache_explicit = false;
    uint64_t seed = 42;
    size_t wbuf_mb = 64, max_wbuf = 4;
    // 0 disables live whole-tree FPR sampling. A value N performs one
    // guaranteed-absent probe after every N normal positive reader Gets.
    uint64_t fpr_sample_every = 0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto nx = [&]() { return std::string(argv[++i]); };
        if (a == "--db") dbdir = nx();
        else if (a == "--load") load_n = std::stoull(nx());
        else if (a == "--churn-ops") churn_ops = std::stoull(nx());
        else if (a == "--write-threads") wthreads = std::stoi(nx());
        else if (a == "--read-threads") rthreads = std::stoi(nx());
        else if (a == "--bg-jobs") bg_jobs = std::stoi(nx());
        else if (a == "--direct") { direct = std::stoi(nx()); direct_explicit = true; }
        else if (a == "--wal-fsync-ms") wal_fsync_ms = std::stoi(nx());
        else if (a == "--block-cache-mb") { block_cache_mb = std::stoi(nx()); bcache_explicit = true; }
        else if (a == "--bloom-bits") bloom_bits = std::stod(nx());
        else if (a == "--leveled") universal = false;
        else if (a == "--compress") compress = true;
        else if (a == "--ribbon") ribbon = true;
        else if (a == "--compaction-readahead-kb") cra_kb = std::stoull(nx());
        else if (a == "--writable-buffer-mb") wfbuf_mb = std::stoull(nx());
        else if (a == "--unordered") unordered = true;
        else if (a == "--stalltune") stalltune = true;
        else if (a == "--no-block-cache") no_bcache = true;
        else if (a == "--block-size-kb") block_kb = std::stoull(nx());
        else if (a == "--seed") seed = std::stoull(nx());
        else if (a == "--write-buffer-mb") wbuf_mb = std::stoull(nx());
        else if (a == "--report-every-s") report_s = std::stoi(nx());
        else if (a == "--preset") preset = nx();
        else if (a == "--stats") want_stats = true;
        else if (a == "--fpr-sample-every") fpr_sample_every = std::stoull(nx());
    }

    DestroyDB(dbdir, Options());
    Options opt;
    opt.create_if_missing = true;
    // FILTER EFFECTIVENESS. axiom reports its false-positive rate every run
    // ("negative FPR (under churn): ... 4.796% of negatives get >=1 spurious candidate");
    // rocks reported nothing, so the two filters were compared on CONFIGURED bits
    // (11.4/key both) with only one side's achieved FPR actually known.
    //
    // This matters even though every lookup in this harness is for a key that EXISTS. In a
    // leveled LSM a positive Get still performs a NEGATIVE filter check at every level the
    // key is not in, and a false positive there costs a wasted block read. So filter quality
    // is already inside the measured read throughput -- it was just invisible.
    //
    // Statistics has a measurable cost, so it is opt-in: without --stats the object is never
    // created and the run is bit-for-bit the previous configuration.
    if (want_stats) {
        opt.statistics = CreateDBStatistics();
        // TICKERS ONLY. The three bloom counters are TICKERS -- per-core sharded atomic
        // counters, nearly free. HISTOGRAMS take a lock per histogram and record on every
        // operation; with 24 reader threads on DB_GET that lock is the bottleneck.
        //
        // MEASURED THE EXPENSIVE WAY FIRST: kExceptDetailedTimers (histograms on) cut reads
        // from ~27-35k/s to ~14-16k/s in comparable late-churn windows, dropped writes ~13%,
        // and starved compaction badly enough that space amp went 1.785 -> 2.973. That last
        // effect also inflates checks-per-Get, so it corrupts the per-lookup FPR derivation
        // as well as the throughput. kExceptHistogramOrTimers keeps the counters we actually
        // read and drops everything that costs.
        opt.statistics->set_stats_level(StatsLevel::kExceptHistogramOrTimers);
    }
    // Match axiom's thread budget: 8 flush + 2 compaction.
    opt.max_background_jobs = bg_jobs;
    opt.max_subcompactions = 2;
    // Match axiom's memtable budget shape.
    opt.write_buffer_size = wbuf_mb << 20;
    opt.max_write_buffer_number = static_cast<int>(max_wbuf);
    opt.min_write_buffer_number_to_merge = 1;
    // Universal ~= axiom's size-tiering. Leveled is RocksDB's default and its strength;
    // --leveled runs that instead so both structures get a fair showing.
    opt.compaction_style = universal ? kCompactionStyleUniversal : kCompactionStyleLevel;
    // Match axiom: data pages UNCOMPRESSED (see the --compress note above).
    if (compress) { opt.compression = kZSTD; opt.compression_opts.level = 3; }
    else { opt.compression = kNoCompression; }
    // THE PAGE-CACHE CONTROL. See header.
    opt.use_direct_reads = (direct != 0);
    opt.use_direct_io_for_flush_and_compaction = (direct != 0);
    opt.compaction_readahead_size = cra_kb << 10;
    opt.writable_file_max_buffer_size = wfbuf_mb << 20;
    opt.avoid_unnecessary_blocking_io = true;
    if (unordered) {
        opt.unordered_write = true;
        // The two are alternative write-path optimisations; pipelining the WAL append
        // ahead of the memtable insert is exactly what unordered_write replaces.
        opt.enable_pipelined_write = false;
    }

    BlockBasedTableOptions bbt;
    // Bloom sized to axiom's measured routing cost (~11.4 b/e), so the index budgets match.
    bbt.filter_policy.reset(ribbon ? NewRibbonFilterPolicy(bloom_bits)
                                   : NewBloomFilterPolicy(bloom_bits, false));
    bbt.block_cache = NewLRUCache(static_cast<size_t>(block_cache_mb) << 20);
    // Keep index+filter resident rather than cached, as in the earlier comparison.
    bbt.cache_index_and_filter_blocks = false;
    if (no_bcache) { bbt.no_block_cache = true; bbt.block_cache = nullptr; }
    if (block_kb) bbt.block_size = block_kb << 10;
    opt.table_factory.reset(NewBlockBasedTableFactory(bbt));

    // ---- PRESET "meta": FACEBOOK'S OWN PUBLISHED BENCHMARK CONFIG ----------------------
    // Transcribed from tools/benchmark.sh in facebook/rocksdb (the script behind their
    // published Performance Benchmarks), write-heavy / leveled path. Using their numbers
    // rather than my reading of the tuning guide, because the two DISAGREE and they are the
    // ones who run this at scale:
    //   subcompactions 1        -- the guide suggested 4; Meta uses 1
    //   l0 trigger 4            -- I had used 8, which is their UNIVERSAL value, on a
    //                              LEVELED tree
    //   write_buffer 128MB x8   -- I had 64MB x5
    //   level multiplier 8      -- I had 10
    //   tfsb 128MB / mbflb 1GB  -- I had 64MB / 512MB (same 8:1 ratio, half the size)
    //   num_levels 8, block_size 8192, bytes_per_sync 1MB, bloom 10
    // DELIBERATELY NOT REPLICATED: their --cache_size of 16GB. This dataset is 9.6GB, so a
    // 16GB block cache would serve every read from RAM and destroy the only read comparison
    // we have. Block cache stays at the 8MB the caller passes.
    if (preset == "meta") {
        opt.compaction_style = kCompactionStyleLevel;
        opt.level0_file_num_compaction_trigger = 4;
        opt.level0_slowdown_writes_trigger = 20;
        opt.level0_stop_writes_trigger = 30;
        opt.num_levels = 8;
        opt.max_bytes_for_level_multiplier = 8;
        opt.write_buffer_size = 128ull << 20;
        opt.max_write_buffer_number = 8;
        opt.min_write_buffer_number_to_merge = 1;
        opt.max_background_jobs = 16;
        opt.max_subcompactions = 1;
        opt.bytes_per_sync = 1ull << 20;
        opt.wal_bytes_per_sync = 1ull << 20;
        opt.target_file_size_base = 128ull << 20;
        opt.max_bytes_for_level_base = 1024ull << 20;
        opt.level_compaction_dynamic_level_bytes = true;
        opt.enable_pipelined_write = !unordered;
        opt.allow_concurrent_memtable_write = true;
        BlockBasedTableOptions ob;
        ob.filter_policy.reset(ribbon ? NewRibbonFilterPolicy(bloom_bits)
                                      : NewBloomFilterPolicy(bloom_bits, false));
        ob.block_cache = NewLRUCache(static_cast<size_t>(block_cache_mb) << 20);
        ob.cache_index_and_filter_blocks = false;
        if (no_bcache) { ob.no_block_cache = true; ob.block_cache = nullptr; }
        ob.block_size = block_kb ? (block_kb << 10) : 8192;
        opt.table_factory.reset(NewBlockBasedTableFactory(ob));
    }

    // ---- PRESET "optimal": ROCKSDB AT ITS BEST, deliberately NOT matched -----------
    // The matched arm handicaps RocksDB to axiom's I/O discipline (O_DIRECT, 8MB cache,
    // 5ms group fsync, zstd, universal). That answers "which DESIGN wins under identical
    // constraints". It does NOT answer "what would you deploy", and publishing only the
    // matched arm would misrepresent RocksDB. This preset is its happy path: buffered I/O,
    // a real block cache, leveled with dynamic level sizing, pipelined writes, LZ4 hot /
    // ZSTD bottommost, smoothed writeback, and RocksDB's own default durability.
    if (preset == "optimal") {
        opt.IncreaseParallelism(8);
        opt.OptimizeLevelStyleCompaction(512ull << 20);
        opt.compaction_style = kCompactionStyleLevel;
        opt.level_compaction_dynamic_level_bytes = true;
        opt.enable_pipelined_write = !unordered;
        opt.allow_concurrent_memtable_write = true;
        // Even at "its best", data compression stays off unless asked: axiom does not
        // compress data, and on random values LZ4/ZSTD are pure CPU cost.
        if (compress) {
            opt.compression = kLZ4Compression;
            opt.bottommost_compression = kZSTD;
        } else {
            opt.compression = kNoCompression;
            opt.bottommost_compression = kNoCompression;
        }
        // Buffered I/O is RocksDB's happy path, but only when --direct was not named.
        if (!direct_explicit) {
            opt.use_direct_reads = false;
            opt.use_direct_io_for_flush_and_compaction = false;
        }
        opt.max_background_jobs = bg_jobs;
        if (stalltune) {
            opt.max_subcompactions = 4;
            opt.max_write_buffer_number = 5;
            opt.min_write_buffer_number_to_merge = 2;
            opt.level0_file_num_compaction_trigger = 8;
            opt.level0_slowdown_writes_trigger = 20;
            opt.level0_stop_writes_trigger = 30;
            opt.target_file_size_base = 64ull << 20;
            opt.max_bytes_for_level_base = 512ull << 20;
            opt.max_bytes_for_level_multiplier = 10;
        }
        opt.bytes_per_sync = 1 << 20;
        opt.wal_bytes_per_sync = 1 << 20;
        BlockBasedTableOptions ob;
        ob.filter_policy.reset(ribbon ? NewRibbonFilterPolicy(bloom_bits)
                                      : NewBloomFilterPolicy(bloom_bits, false));
        ob.block_cache = NewLRUCache(bcache_explicit
                                         ? (static_cast<size_t>(block_cache_mb) << 20)
                                         : (4ull << 30));
        ob.cache_index_and_filter_blocks = false;
        if (no_bcache) { ob.no_block_cache = true; ob.block_cache = nullptr; }
        ob.block_size = block_kb ? (block_kb << 10) : (16 * 1024);
        opt.table_factory.reset(NewBlockBasedTableFactory(ob));
    }

    DB* db = nullptr;
    Status s = DB::Open(opt, dbdir, &db);
    if (!s.ok()) { fprintf(stderr, "open failed: %s\n", s.ToString().c_str()); return 1; }

    WriteOptions wo;
    wo.sync = false;   // per-write fsync would be far stricter than axiom; we group below.

    // Group-fsync thread at axiom's interval. This is the single most important matched
    // knob: unsynced RocksDB vs 5ms-synced axiom is not a comparison, it is a durability
    // difference worth ~half the read throughput.
    std::thread fsyncer;
    if (wal_fsync_ms > 0) {
        fsyncer = std::thread([&] {
            while (!g_stop.load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(wal_fsync_ms));
                db->FlushWAL(/*sync=*/true);
            }
        });
    }

    // Same key/value shape as --test-churn: keys 24-40B, values 16-256B, counter-suffixed.
    //
    // KEY GENERATION MUST BE A PURE FUNCTION OF THE INDEX. The obvious version -- one RNG
    // per writer thread, advanced across that thread's keys -- makes a key depend on how
    // many keys the thread produced before it, so a reader cannot reconstruct it from the
    // index. Every Get would then MISS, and the benchmark would measure bloom-filter
    // rejection instead of reads. Seeding per index fixes that: load, churn, and readers
    // all derive the identical key for a given idx.
    auto key_rng = [&](uint64_t idx) {
        return std::mt19937_64(seed ^ (idx * 0x9E3779B97F4A7C15ULL));
    };
    // RECORD SIZES MUST MATCH AXIOM EXACTLY, or the head-to-head measures payload, not
    // engine. axiom's churn (src/main.cpp:4026 make_key, :4039 do_put) uses a FIXED 24-byte
    // key -- 16 random bytes then the counter big-endian -- and a value length drawn
    // uniformly from [16,128] inclusive, mean 72, so its mean record is 96 bytes. The first
    // draft of this harness used kl in [24,40] and vl in [16,256], mean record 168 bytes:
    // RocksDB was moving 1.75x more logical bytes per operation, which silently inflated
    // axiom's ops/s advantage by that factor. Same layout, same lengths, same distribution.
    auto make_kv = [&](uint64_t idx, std::string& k, std::string& v) {
        std::mt19937_64 r = key_rng(idx);
        const int kl = 24;
        const int vl = 16 + (int)(r() % 113);   // [16,128] inclusive, mean 72
        k.resize(kl); v.resize(vl);
        for (int j = 0; j < kl - 8; j++) k[j] = (char)(r() & 0xFF);
        for (int j = 0; j < 8; j++) k[kl - 8 + j] = (char)((idx >> (8 * (7 - j))) & 0xFF);
        for (int j = 0; j < vl; j++) v[j] = (char)(r() & 0xFF);
    };

    const auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };

    // Reporter: 1s windows of r/s and w/s, same shape as axiom's so the logs are comparable.
    std::thread reporter([&] {
        uint64_t lr = 0, lw = 0, lfpr_n = 0, lfpr_q = 0, lfpr_fp = 0;
        while (!g_stop.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::seconds(report_s));
            const uint64_t r = g_reads.load(), w = g_writes.load();
            printf("  [%.3f s] w/s=%llu r/s=%llu\n", elapsed(),
                   (unsigned long long)((w - lw) / report_s),
                   (unsigned long long)((r - lr) / report_s));
            if (fpr_sample_every != 0) {
                const uint64_t n = g_fpr_probes.load();
                const uint64_t q = g_fpr_queries_with_fp.load();
                const uint64_t fp = g_fpr_fp_checks.load();
                const uint64_t dn = n - lfpr_n;
                const uint64_t dq = q - lfpr_q;
                const uint64_t dfp = fp - lfpr_fp;
                if (dn != 0)
                    printf("  [%.3f s] LIVE_FPR probes=%llu global_pct=%.4f mean_fp=%.6f\n",
                           elapsed(), (unsigned long long)dn,
                           100.0 * (double)dq / (double)dn,
                           (double)dfp / (double)dn);
                lfpr_n = n; lfpr_q = q; lfpr_fp = fp;
            }
            fflush(stdout);
            lr = r; lw = w;
        }
    });

    // ---- LOAD ----
    {
        std::vector<std::thread> th;
        for (int t = 0; t < wthreads; t++) {
            th.emplace_back([&, t] {
                std::string k, v;
                for (uint64_t i = t; i < load_n; i += wthreads) {
                    make_kv(i, k, v);
                    db->Put(wo, k, v);
                    g_writes.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (auto& x : th) x.join();
    }
    printf("  [%.3f s] load done (%llu keys)\n", elapsed(), (unsigned long long)load_n);
    fflush(stdout);

    // ---- CHURN + concurrent reads ----
    std::vector<std::thread> rd;
    for (int t = 0; t < rthreads; t++) {
        rd.emplace_back([&, t] {
            PerfContext* pc = get_perf_context();
            std::mt19937_64 r(seed * 7919 + t);
            std::string k, v, got;
            uint64_t local_reads = 0;
            uint64_t absent_idx = (1ULL << 63) + (uint64_t)t * (1ULL << 48);
            while (!g_stop.load(std::memory_order_relaxed)) {
                const uint64_t idx = r() % load_n;
                make_kv(idx, k, v);   // pure function of idx: load and reader agree
                if (db->Get(ReadOptions(), k, &got).ok())
                    g_read_hits.fetch_add(1, std::memory_order_relaxed);
                g_reads.fetch_add(1, std::memory_order_relaxed);
                ++local_reads;

                if (fpr_sample_every != 0 && local_reads % fpr_sample_every == 0) {
                    // The workload only inserts suffixes [0, load_n). The high-bit
                    // counter range is disjoint, so every sampled Get is truly absent.
                    make_kv(absent_idx++, k, v);
                    SetPerfLevel(PerfLevel::kEnableCount);
                    pc->Reset();
                    const Status ng = db->Get(ReadOptions(), k, &got);
                    const uint64_t hits = pc->bloom_sst_hit_count;
                    const uint64_t misses = pc->bloom_sst_miss_count;
                    SetPerfLevel(PerfLevel::kDisable);
                    if (!ng.IsNotFound()) {
                        fprintf(stderr, "LIVE_FPR invariant failure: absent key returned %s\n",
                                ng.ToString().c_str());
                    }
                    g_fpr_probes.fetch_add(1, std::memory_order_relaxed);
                    if (hits != 0)
                        g_fpr_queries_with_fp.fetch_add(1, std::memory_order_relaxed);
                    g_fpr_fp_checks.fetch_add(hits, std::memory_order_relaxed);
                    g_fpr_negative_checks.fetch_add(hits + misses, std::memory_order_relaxed);
                }
            }
        });
    }
    {
        std::vector<std::thread> th;
        for (int t = 0; t < wthreads; t++) {
            th.emplace_back([&, t] {
                std::mt19937_64 r(seed * 31 + t);
                std::string k, v;
                for (uint64_t i = t; i < churn_ops; i += wthreads) {
                    const uint64_t idx = r() % load_n;
                    make_kv(idx, k, v);
                    db->Put(wo, k, v);
                    g_writes.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (auto& x : th) x.join();
    }
    printf("  [%.3f s] churn done\n", elapsed());
    fflush(stdout);

    g_stop.store(true);
    for (auto& x : rd) x.join();
    reporter.join();
    if (fsyncer.joinable()) fsyncer.join();

    std::string sst, num;
    db->GetProperty("rocksdb.total-sst-files-size", &sst);
    db->GetProperty("rocksdb.estimate-num-keys", &num);
    // REPORT WHAT WAS APPLIED, NOT WHAT WAS PARSED. The optimal preset mutates `opt`
    // directly and never writes back to the CLI variables, so printing those said
    // "direct=1 block_cache_mb=8 universal" for a run that was actually buffered, leveled
    // and 4GB-cached. A config line that disagrees with the run is worse than none: it
    // took a 12x read result to notice, and only because the number was impossible.
    printf("CONFIG preset=%s direct_reads=%d direct_flush_cmp=%d wal_fsync_ms=%d "
           "filter=%s%.1f compaction=%s pipelined=%d dyn_level=%d compression=%s "
           "cra=%zuKB wbuf=%zuMB unordered=%d subc=%d l0trig=%d/%d/%d blk=%zuB nobc=%d\n",
           preset.c_str(), (int)opt.use_direct_reads,
           (int)opt.use_direct_io_for_flush_and_compaction, wal_fsync_ms,
           ribbon ? "ribbon" : "bloom", bloom_bits,
           opt.compaction_style == kCompactionStyleLevel ? "leveled" : "universal",
           (int)opt.enable_pipelined_write, (int)opt.level_compaction_dynamic_level_bytes,
           opt.compression == kNoCompression ? "none" : "on",
           (size_t)(opt.compaction_readahead_size >> 10),
           (size_t)(opt.writable_file_max_buffer_size >> 20),
           (int)opt.unordered_write, (int)opt.max_subcompactions,
           opt.level0_file_num_compaction_trigger,
           opt.level0_slowdown_writes_trigger,
           opt.level0_stop_writes_trigger,
           (size_t)(block_kb ? (block_kb<<10) : (preset=="meta" ? 8192 : (preset=="optimal" ? 16384 : 4096))),
           (int)no_bcache);
    printf("RESULT reads=%llu read_hits=%llu writes=%llu wall=%.1fs sst_bytes=%s est_keys=%s\n",
           (unsigned long long)g_reads.load(), (unsigned long long)g_read_hits.load(),
           (unsigned long long)g_writes.load(), elapsed(), sst.c_str(), num.c_str());

    if (fpr_sample_every != 0) {
        const uint64_t n = g_fpr_probes.load();
        const uint64_t q = g_fpr_queries_with_fp.load();
        const uint64_t fp = g_fpr_fp_checks.load();
        const uint64_t checks = g_fpr_negative_checks.load();
        printf("LIVE_FPR_FINAL sample_every=%llu probes=%llu queries_with_fp=%llu "
               "global_fpr_pct=%.6f fp_checks=%llu mean_fp_per_query=%.6f "
               "negative_checks=%llu per_check_fpr_pct=%.6f\n",
               (unsigned long long)fpr_sample_every, (unsigned long long)n,
               (unsigned long long)q, n ? 100.0 * (double)q / (double)n : 0.0,
               (unsigned long long)fp, n ? (double)fp / (double)n : 0.0,
               (unsigned long long)checks,
               checks ? 100.0 * (double)fp / (double)checks : 0.0);
    }

    // Report physical filter/index density independently of --stats. Statistics
    // collection is unnecessary for this table-property accounting and should
    // not be required merely to verify an equal-memory filter experiment.
    {
        TablePropertiesCollection tpc;
        if (db->GetPropertiesOfAllTables(&tpc).ok()) {
            uint64_t fbytes = 0, ibytes = 0, entries = 0, tables = 0;
            for (const auto& kv : tpc) {
                if (!kv.second) continue;
                fbytes += kv.second->filter_size;
                ibytes += kv.second->index_size;
                entries += kv.second->num_entries;
                ++tables;
            }
            printf("FILTERMEM_FINAL kind=%s configured_bits=%.4f filter_bytes=%llu "
                   "index_bytes=%llu entries=%llu tables=%llu actual_bits_per_entry=%.6f "
                   "index_bits_per_entry=%.6f\n",
                   ribbon ? "ribbon" : "bloom", bloom_bits,
                   (unsigned long long)fbytes, (unsigned long long)ibytes,
                   (unsigned long long)entries, (unsigned long long)tables,
                   entries ? 8.0 * (double)fbytes / (double)entries : 0.0,
                   entries ? 8.0 * (double)ibytes / (double)entries : 0.0);
        }
    }

    if (opt.statistics) {
        // THE THREE TICKERS AND WHAT THEY ACTUALLY MEAN -- easy to misread:
        //   BLOOM_FILTER_USEFUL             filter said NO, block read avoided (true negative)
        //   BLOOM_FILTER_FULL_POSITIVE      filter said YES (true positives + false positives)
        //   BLOOM_FILTER_FULL_TRUE_POSITIVE filter said YES and the key was really there
        // So false positives = FULL_POSITIVE - FULL_TRUE_POSITIVE, and the denominator for a
        // false-positive RATE is the number of checks where the key was genuinely absent:
        //   negatives = USEFUL + (FULL_POSITIVE - FULL_TRUE_POSITIVE)
        // Dividing FPs by total checks instead would silently fold in the true positives and
        // report a number several times too small. Every Get here is for a key that EXISTS,
        // but it still probes every level the key is NOT in, and those are the negatives.
        auto& s = *opt.statistics;
        const uint64_t useful = s.getTickerCount(BLOOM_FILTER_USEFUL);
        const uint64_t fullpos = s.getTickerCount(BLOOM_FILTER_FULL_POSITIVE);
        const uint64_t truepos = s.getTickerCount(BLOOM_FILTER_FULL_TRUE_POSITIVE);
        const uint64_t fp = fullpos > truepos ? fullpos - truepos : 0;
        const uint64_t negatives = useful + fp;
        printf("FILTER kind=%s bits=%.1f useful=%llu full_positive=%llu true_positive=%llu "
               "false_positive=%llu negatives=%llu fpr_pct=%.4f checks=%llu\n",
               ribbon ? "ribbon" : "bloom", bloom_bits,
               (unsigned long long)useful, (unsigned long long)fullpos,
               (unsigned long long)truepos, (unsigned long long)fp,
               (unsigned long long)negatives,
               negatives ? 100.0 * (double)fp / (double)negatives : 0.0,
               (unsigned long long)(useful + fullpos));

        // ACTUAL FILTER BYTES, not the configured number.
        //
        // NewRibbonFilterPolicy's argument is BLOOM-EQUIVALENT bits per key: it asks for the
        // FPR bloom would give at that many bits and then delivers it in roughly 30% less
        // space. So "--bloom-bits 11.4 --ribbon" is not an 11.4-bit filter -- it is an ~8-bit
        // filter with an 11.4-bit filter's FPR, i.e. ribbon has been competing on a SMALLER
        // memory budget. Measured: ribbon 0.5250%/check vs bloom 0.5288% -- the same FPR, as
        // designed, which is why the configured number cannot be used as the memory axis.
        //
        // filter_size and num_entries come from the SST table properties, so this is the real
        // on-disk (and, with no_block_cache, TableReader-resident) filter cost per key.
        TablePropertiesCollection tpc;
        if (db->GetPropertiesOfAllTables(&tpc).ok()) {
            // INDEX TOO, so the comparison is symmetric. axiom's routing_bpe folds in its
            // fence pointers (0.729 bits/entry), which are its INDEX, not its filter --
            // quoting that against a filter-only 11.4 put our index on our side of the scale
            // and left RocksDB's off entirely. The honest pairing is
            // filter-vs-filter (axiom filter_bpe 10.5569) and index-vs-index (axiom fences).
            uint64_t fbytes = 0, ibytes = 0, fentries = 0, ntab = 0;
            for (const auto& kv : tpc) {
                if (!kv.second) continue;
                fbytes   += kv.second->filter_size;
                ibytes   += kv.second->index_size;
                fentries += kv.second->num_entries;
                ++ntab;
            }
            printf("FILTERMEM kind=%s configured_bits=%.1f filter_bytes=%llu index_bytes=%llu "
                   "entries=%llu tables=%llu actual_bits_per_key=%.4f index_bits_per_key=%.4f\n",
                   ribbon ? "ribbon" : "bloom", bloom_bits,
                   (unsigned long long)fbytes, (unsigned long long)ibytes,
                   (unsigned long long)fentries, (unsigned long long)ntab,
                   fentries ? 8.0 * (double)fbytes / (double)fentries : 0.0,
                   fentries ? 8.0 * (double)ibytes / (double)fentries : 0.0);
        }
    }
    delete db;
    return 0;
}
