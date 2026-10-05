#include <iostream>
#include "storage_io.h"
#include <random>
#include <chrono>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <optional>
#include <memory>
#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>
#include "trl_map.h"
#include "database.h"
#include "io_account.h"
#include "sweep_report.h"   // per-second read metrics during the sweep phases
#include "dump_metadata.h"
#include "bucket_metadata.h"
#include "varint.h"
#include <fcntl.h>
#include <unistd.h>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include "../tests/test_shift_bits.h"
#include "../tests/test_trlmap_serialize.h"
#include "../tests/test_absl_btree_mem.h"
#include "sorted_run_reader.h"
#include <xxh3.h>
#include "compaction.h"
#include "rinne_rt.h"
#if defined(__linux__) && defined(__GLIBC__)
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <dirent.h>
#endif

// Rinne pool committed-page diagnostic (defined in lib/rinne/src/rinne_rt.cpp,
// not exposed in rinne_rt.h): prints per-class ghost/window committed bytes.
extern "C" void rinne_dump_pool_stats(void);

// Perf FIFO control: send "enable" or "disable" to toggle perf sampling.
// Only active when /tmp/perf_ctl FIFO exists (i.e., perf was started with --control).
static void PerfControl(const char* cmd) {
    struct stat st;
    if (axiom::storage::stat("/tmp/perf_ctl", &st) != 0) return;
    int fd = axiom::storage::open("/tmp/perf_ctl", O_WRONLY);
    if (fd < 0) return;
    size_t len = strlen(cmd);
    ssize_t wr = axiom::storage::write(fd, cmd, len);
    (void)wr;
    axiom::storage::close(fd);
    // Wait for ack if available
    if (axiom::storage::stat("/tmp/perf_ack", &st) == 0) {
        int afd = axiom::storage::open("/tmp/perf_ack", O_RDONLY);
        if (afd >= 0) {
            char buf[8];
            ssize_t rd = axiom::storage::read(afd, buf, sizeof(buf));
            (void)rd;
            axiom::storage::close(afd);
        }
    }
}
static void PerfEnable()  { PerfControl("enable\n"); }
static void PerfDisable() { PerfControl("disable\n"); }

namespace {

// Multi-level TRLMap get-test: level line is "bsp,la,vb,vmin,vmax,weight" (vb=0 => auto from range in TRLMap).
bool ParseLevelCsv(const std::string& s, axiom::TRLMap::LevelConfig* cfg, uint32_t* weight) {
    std::vector<long> parts;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            if (cur.empty()) return false;
            parts.push_back(std::stol(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) parts.push_back(std::stol(cur));
    if (parts.size() != 6) return false;
    if (parts[0] < 0 || parts[0] > 255 || parts[1] < 0 || parts[1] > 255 || parts[2] < 0 || parts[2] > 255) return false;
    cfg->bitSpacePower = static_cast<uint8_t>(parts[0]);
    cfg->lookaheadBits = static_cast<uint8_t>(parts[1]);
    cfg->valueBits = static_cast<uint8_t>(parts[2]);
    if (parts[3] < 0 || parts[3] > 65535 || parts[4] < 0 || parts[4] > 65535) return false;
    cfg->valueMin = static_cast<uint16_t>(parts[3]);
    cfg->valueMax = static_cast<uint16_t>(parts[4]);
    if (parts[5] < 0) return false;
    *weight = static_cast<uint32_t>(parts[5]);
    return true;
}

// JSON: { "weights": [1,8,64], "levels": [ { "bitSpacePower", "lookaheadBits", "valueBits", "valueMin", "valueMax" }, ... ] }
bool LoadLevelsFromJsonFile(const std::string& path,
                            std::vector<axiom::TRLMap::LevelConfig>* out_levels,
                            std::vector<uint32_t>* out_weights) {
    axiom::storage::ifstream f(path);
    if (!f.is_open()) return false;
    nlohmann::json j;
    try {
        f >> j;
    } catch (...) {
        return false;
    }
    if (!j.contains("levels") || !j["levels"].is_array() || j["levels"].empty()) return false;
    out_levels->clear();
    out_weights->clear();
    for (const auto& item : j["levels"]) {
        axiom::TRLMap::LevelConfig c;
        c.bitSpacePower = static_cast<uint8_t>(item.at("bitSpacePower").get<int>());
        c.lookaheadBits = static_cast<uint8_t>(item.at("lookaheadBits").get<int>());
        if (item.contains("valueBits") && !item["valueBits"].is_null())
            c.valueBits = static_cast<uint8_t>(item.at("valueBits").get<int>());
        else
            c.valueBits = 0;
        c.valueMin = static_cast<uint16_t>(item.at("valueMin").get<int>());
        c.valueMax = static_cast<uint16_t>(item.at("valueMax").get<int>());
        out_levels->push_back(c);
    }
    if (j.contains("weights") && j["weights"].is_array()) {
        for (const auto& w : j["weights"]) {
            if (!w.is_number_unsigned() && !w.is_number_integer()) return false;
            int wi = w.get<int>();
            if (wi < 0) return false;
            out_weights->push_back(static_cast<uint32_t>(wi));
        }
        if (out_weights->size() != out_levels->size()) return false;
    } else {
        out_weights->assign(out_levels->size(), 1u);
    }
    return true;
}

// Linux: resident set size from /proc/self/status (whole process; use paired snapshots for deltas).
bool ReadLinuxVmRssKb(long long* out_kb) {
    axiom::storage::ifstream in("/proc/self/status");
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() >= 6 && line.rfind("VmRSS:", 0) == 0) {
            std::istringstream iss(line.substr(6));
            long long kb = 0;
            std::string unit;
            if (iss >> kb >> unit) {
                *out_kb = kb;
                return true;
            }
        }
    }
    return false;
}

// ─── Latency histogram (P7 metric block) ───────────────────────────────────────
// Every latency figure this harness produced was a MEAN (read_ns / reads), which
// cannot show a stall: a 4-second pause spread over a 10s window of 500k operations
// moves the mean by 8us and is invisible. RocksDB reports p50/p99/p99.9/p99.99 for
// every benchmark in its published suite, and stall behaviour only shows up out there
// in the tail. DBTest'18 likewise says to report robust statistics rather than
// averages, since "averages should only be used if there is no variance in the result
// measurement, which is almost never the case in benchmarking".
//
// HdrHistogram-lite: 8 linear sub-buckets per octave, so ~12% worst-case bucket error,
// in 512 buckets covering 1ns to ~10^18 ns. Instances are PER-THREAD and merged on
// read -- a shared atomic array would serialise on a handful of hot cache lines at the
// ~500k ops/s these paths run at, which would distort the very thing being measured.
class LatencyHistogram {
public:
    static constexpr int kBuckets = 512;

    static int IndexFor(uint64_t v) {
        if (v < 8) return static_cast<int>(v);
        const int oct = 63 - __builtin_clzll(v);
        const int sub = static_cast<int>((v >> (oct - 3)) & 7);
        const int idx = (oct - 2) * 8 + sub;
        return idx < kBuckets ? idx : kBuckets - 1;
    }
    static uint64_t ValueFor(int idx) {
        if (idx < 8) return static_cast<uint64_t>(idx);
        const int oct = idx / 8 + 2;
        const int sub = idx % 8;
        return static_cast<uint64_t>(8 + sub) << (oct - 3);
    }

    void Add(uint64_t v) { buckets_[IndexFor(v)]++; }
    void Merge(const LatencyHistogram& o) {
        for (int i = 0; i < kBuckets; i++) buckets_[i] += o.buckets_[i];
    }
    uint64_t Count() const {
        uint64_t n = 0;
        for (int i = 0; i < kBuckets; i++) n += buckets_[i];
        return n;
    }
    // Nearest-rank percentile. Returns the bucket's lower bound, so reported values
    // are conservative (never overstate how fast we were).
    uint64_t Percentile(double p) const {
        const uint64_t total = Count();
        if (total == 0) return 0;
        const uint64_t target = static_cast<uint64_t>(p / 100.0 * static_cast<double>(total));
        uint64_t acc = 0;
        for (int i = 0; i < kBuckets; i++) {
            acc += buckets_[i];
            if (acc >= target) return ValueFor(i);
        }
        return ValueFor(kBuckets - 1);
    }
    uint64_t Max() const {
        for (int i = kBuckets - 1; i >= 0; i--) if (buckets_[i]) return ValueFor(i);
        return 0;
    }

private:
    uint64_t buckets_[kBuckets] = {0};
};

// Registry of per-thread histograms. Snapshot() while threads are still running is a
// benign race (torn reads of individual counters at worst); the reported end-of-phase
// numbers are taken after the producing threads have joined.
class HistogramRegistry {
public:
    LatencyHistogram* NewThreadHistogram() {
        auto h = std::make_unique<LatencyHistogram>();
        LatencyHistogram* raw = h.get();
        std::lock_guard<std::mutex> l(mu_);
        owned_.push_back(std::move(h));
        return raw;
    }
    LatencyHistogram Snapshot() const {
        LatencyHistogram out;
        std::lock_guard<std::mutex> l(mu_);
        for (const auto& h : owned_) out.Merge(*h);
        return out;
    }
    // "  label  n=.. p50=..us p99=..us p99.9=..us p99.99=..us max=..us"
    void Print(const char* label) const {
        const LatencyHistogram h = Snapshot();
        const double us = 1000.0;
        std::cout << "  " << label << " n=" << h.Count()
                  << " p50=" << h.Percentile(50) / us
                  << "us p99=" << h.Percentile(99) / us
                  << "us p99.9=" << h.Percentile(99.9) / us
                  << "us p99.99=" << h.Percentile(99.99) / us
                  << "us max=" << h.Max() / us << "us" << std::endl;
    }
private:
    mutable std::mutex mu_;
    std::vector<std::unique_ptr<LatencyHistogram>> owned_;
};

// glibc heap breakdown: complements VmRSS (which counts resident pages for the whole heap, including allocator
// metadata, free-list memory, and padding). mallinfo2 is glibc-specific; fields are documented in mallinfo(3).
void PrintGlibcMallocHeapStats(const char* label) {
#if defined(__linux__) && defined(__GLIBC__) && \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && defined(__GLIBC_MINOR__) && __GLIBC_MINOR__ >= 33))
    const struct mallinfo2 mi = mallinfo2();
    const size_t heap_total = mi.arena + mi.hblkhd;
    std::cout << "[glibc malloc] " << label << ": arena+sbrk_heap=" << mi.arena << " B, mmap_heap=" << mi.hblkhd
              << " B (heap_total=" << heap_total
              << " B), in_use(uordblks)=" << mi.uordblks << " B, free_bins(fordblks)=" << mi.fordblks
              << " B — difference (heap_total - in_use) is allocator slack + fragmentation in resident heap"
              << std::endl;
#elif defined(__linux__) && defined(__GLIBC__)
    std::cout << "[glibc malloc] " << label << ": (use glibc >= 2.33 for mallinfo2 heap stats)" << std::endl;
#else
    (void)label;
#endif
}

} // namespace

void PrintUsage(const char* programName) {
    std::cout << "Usage:" << std::endl;
    std::cout << "  " << programName << " --print-sizes" << std::endl;
    std::cout << "  " << programName << " --estimate-trl-multi-bits <levels.json> <total_elements>" << std::endl;
    std::cout << "  " << programName
              << " --test-trlmap [--levels-json <path>] [--level-load-fill-ratio R] [--level-load-poll-ms M] [--seed N] "
                 "[num_threads] [num_elements]"
              << std::endl;
    std::cout << "      R<=1: widen when avg packed entries/chunk > R*kTrlSlotsPerChunk. R>1: when avg packed bits/slot > R (e.g. 7)."
              << std::endl;
    std::cout << "  " << programName << " --test-trlmap-get [--bit-space-power N] [--num-insertions N] [--lookahead-bits N] [--max-value N] [--seed N] [--get-threads T] [--no-verify]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-get --levels-json <path> [--num-insertions N] [--seed N] [--get-threads T] [--no-verify]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-get --level bsp,la,vb,vmin,vmax,w [--level ...] [--num-insertions N] [--seed N] [--get-threads T] [--no-verify]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-get-negative [--levels-json <path> | --level ...] [--num-insertions N] [--num-probes N] [--seed N]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-get-negative [--bit-space-power N] [--num-insertions N] [--num-probes N] [--lookahead-bits N] [--max-value N] [--seed N]" << std::endl;
    std::cout << "  " << programName << " --test-insertion [num_threads] [kv_pairs_per_thread] [wal_max_bytes] [wal_max_entries] [seed]" << std::endl;
    std::cout << "  " << programName << " --test-get [num_threads] [gets_per_thread] [seed] [num_keys_to_dump]" << std::endl;
    std::cout << "  " << programName << " --test-shift-bits" << std::endl;
    std::cout << "  " << programName
              << " --test-absl-btree-mem [--num-insertions N] [--num-deletions M] [--seed N]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-serialize [seed] [bit-space-power] [num-elements] [lookahead-bits]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-persistence [--clear-data] [--seed N] [--bit-space-power N] [--lookahead-bits N] [--value-bits N] [--num-insertions N]" << std::endl;
    std::cout << "  " << programName << " --test-sorted-run-reader [--clear-data] [--seed N] [--num-insertions N] [--min-key-len N] [--max-key-len N] [--min-value-len N] [--max-value-len N] [--log-entries] [--dump-mismatch-hex]" << std::endl;
    std::cout << "  " << programName << " --test-compaction [--clear-data] [--seed N] [--num-insertions N] [--bit-space-power N] [--value-bits N] [--lookahead-bits N] [--min-key-len N] [--max-key-len N] [--min-value-len N] [--max-value-len N]" << std::endl;
    std::cout << "  " << programName << " --test-tiered-db [--clear-data] [--seed N] [--num-insertions N] [--k-l0 N] [--k-general N] [--bit-space-power N] [--lookahead-bits N] [--memtable-bytes N] [--neg-probes N] [--trl-sample N]" << std::endl;
    std::cout << "  " << programName << " --test-startup [data_directory]" << std::endl;
    std::cout << "  " << programName << " --inspect-chk <path_to_.chk_file>" << std::endl;
    std::cout << "  " << programName << " --dump-keys <bucket_id> <num_to_dump> [data_directory]" << std::endl;
    std::cout << "  " << programName << " --dump-prefix-info <bucket_id> [data_directory]" << std::endl;
    std::cout << "  " << programName << " --dump-chunk-separators <bucket_id> <chunk_index> [data_directory]" << std::endl;
    std::cout << "  " << programName << " --dump-bmeta <file_path>" << std::endl;
    std::cout << "  " << programName << " --dump-vpmeta <file_path>" << std::endl;
    std::cout << "  " << programName << " --dump-plmeta <file_path>" << std::endl;
    std::cout << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  --print-sizes              Print size information for TRLMap chunks" << std::endl;
    std::cout << "  --estimate-trl-multi-bits Print modeled bit total + uniform-hash avg entries/chunk (JSON + element split)" << std::endl;
    std::cout << "  --test-trlmap              Test TRLMap insertion performance" << std::endl;
    std::cout << "  --test-trlmap-get          Test TRLMap Get (single-level defaults, or --levels-json / repeated --level)" << std::endl;
    std::cout << "  --test-trlmap-get-negative Get on keys never inserted (disjoint key family); reports returned value counts" << std::endl;
    std::cout << "  --test-insertion           Test Database Put operation with random key-value pairs" << std::endl;
    std::cout << "  --test-get                 Test Database Get operation with random keys" << std::endl;
    std::cout << "  --test-shift-bits          Test ShiftBitsRight function" << std::endl;
    std::cout << "  --test-absl-btree-mem      Sequential uint64 keys, random values; optional distinct key"
              << std::endl;
    std::cout << "                             deletions in [0,N); VmRSS + uordblks deltas" << std::endl;
    std::cout << "  --test-trlmap-serialize    Test TRLMap serialize + persistence/replay (optional seed, bit-space-power, num-elements, lookahead-bits)" << std::endl;
    std::cout << "  --test-trlmap-persistence  Test TRLMap persistence across DB restart (uses build/test-data); --clear-data, --seed, --bit-space-power, --lookahead-bits, --value-bits" << std::endl;
    std::cout << "  --test-sorted-run-reader   Insert, flush, then verify SortedRunReader (--min-key-len, --max-key-len, --min-value-len, --max-value-len)" << std::endl;
    std::cout << "  --test-compaction          Insert in two batches with flush between; compact the two runs; verify (second-run-wins dedup)" << std::endl;
    std::cout << "  --test-startup             Start database and print bucket statistics" << std::endl;
    std::cout << "  --dump-keys                Dump keys from a bucket (hex format)" << std::endl;
    std::cout << "  --dump-prefix-info         Dump prefix info (prefix, diff_depth, differentiator) for each page" << std::endl;
    std::cout << "  --dump-chunk-separators    Dump chunk separator data for a given chunk (hex format)" << std::endl;
    std::cout << "  --dump-bmeta               Dump bucket metadata file (fence entries)" << std::endl;
    std::cout << "  --dump-vpmeta               Dump valid pages metadata file (bitmap)" << std::endl;
    std::cout << "  --dump-plmeta               Dump prefix length metadata file (bitmap)" << std::endl;
    std::cout << std::endl;
    std::cout << "Arguments:" << std::endl;
    std::cout << "  num_threads                 Number of threads (default: 1)" << std::endl;
    std::cout << "  num_elements                Total number of elements for TRLMap test (default: 1024000000)" << std::endl;
    std::cout << "  --bit-space-power N         Power of 2 for TRLMap bit space size (default: 20)" << std::endl;
    std::cout << "  --num-insertions N          Number of (key, value) pairs to insert (default: 1000)" << std::endl;
    std::cout << "  --lookahead-bits N          Number of lookahead bits (default: 3)" << std::endl;
    std::cout << "  --max-value N               Maximum value that can be inserted (default: 63)" << std::endl;
    std::cout << "  --seed N                    Random seed for reproducible tests (optional)" << std::endl;
    std::cout << "  --min-key-len N             Minimum key length for SortedRunReader test (default: 24)" << std::endl;
    std::cout << "  --max-key-len N             Maximum key length for SortedRunReader test (default: 40)" << std::endl;
    std::cout << "  --min-value-len N           Minimum value length for SortedRunReader test (default: 16)" << std::endl;
    std::cout << "  --max-value-len N           Maximum value length for SortedRunReader test (default: 256)" << std::endl;
    std::cout << "  --log-entries               SortedRunReader test: log each entry's varint/position to stderr" << std::endl;
    std::cout << "  --dump-mismatch-hex         SortedRunReader test: on mismatch, dump ref/run key and value hex" << std::endl;
    std::cout << "  kv_pairs_per_thread         Number of key-value pairs per thread for insertion test (default: 1000)" << std::endl;
    std::cout << "  gets_per_thread             Number of Get operations per thread for Get test (default: 1000)" << std::endl;
    std::cout << "  wal_max_bytes               WAL buffer max bytes threshold (default: 64KB)" << std::endl;
    std::cout << "  wal_max_entries             WAL buffer max entries threshold (default: 1000)" << std::endl;
    std::cout << "  seed                        Random seed for reproducible tests (default: random)" << std::endl;
    std::cout << "  num_keys_to_dump            Number of keys to dump in hex format (default: 0, only from thread 0)" << std::endl;
    std::cout << "  bucket_id                   Bucket identifier (e.g., bucket-0)" << std::endl;
    std::cout << "  num_to_dump                 Number of keys to dump" << std::endl;
    std::cout << "  data_directory              Data directory path (default: ./test_data)" << std::endl;
    std::cout << "  file_path                   Path to metadata file to dump" << std::endl;
}

void TestTRLMap(int numThreads, int numElements) {
    std::cout << "=== TRLMap Insertion Test ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Total elements: " << numElements << std::endl;
    
    // Initialize TRL map with bit-space size of 2^29 and 3 bits of lookahead
    uint64_t bitSpaceSize = 1ULL << 29;
    axiom::TRLMap trlMap(bitSpaceSize, 3, 16);  // 3 bits lookahead, 16 bits value = 20 bits per entry total
    
    int elementsPerThread = numElements / numThreads;
    
    // Pre-generate thread seeds for randomness
    std::random_device rd;
    std::mt19937 masterRNG(rd());
    std::vector<uint64_t> threadSeeds(numThreads);
    for (int i = 0; i < numThreads; i++) {
        threadSeeds[i] = masterRNG();
    }
    
    // Record start time
    auto start = std::chrono::high_resolution_clock::now();
    
    // Track per-thread times
    std::vector<std::chrono::nanoseconds> threadTimes(numThreads);
    std::mutex timesMutex;
    
    // Launch threads
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            // Create RNG for this thread
            std::mt19937 rng(threadSeeds[threadID]);
            std::uniform_int_distribution<int> keyLenDist(24, 40);
            std::uniform_int_distribution<uint8_t> byteDist(0, 255);
            std::uniform_int_distribution<uint16_t> valueDist(1, 63);
            
            // Create key buffer with enough capacity for max key length (40 bytes)
            std::vector<uint8_t> key;
            key.reserve(41);
            
            // Record thread start time
            auto threadStart = std::chrono::high_resolution_clock::now();
            
            // Insert elements, generating keys on the fly
            for (int i = 0; i < elementsPerThread; i++) {
                // Clear key buffer but maintain capacity
                key.clear();
                
                // Randomly generate key length between 24 and 40 bytes
                int keyLen = keyLenDist(rng);
                
                // Generate random bytes and append to key buffer
                for (int j = 0; j < keyLen; j++) {
                    key.push_back(byteDist(rng));
                }
                
                // Randomly generate a value between 1 and 63
                uint16_t value = valueDist(rng);
                
                // Use Put to insert
                trlMap.Put(key.data(), key.size(), value);
            }
            
            // Record thread elapsed time
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            
            std::lock_guard<std::mutex> lock(timesMutex);
            threadTimes[threadID] = threadElapsed;
        });
    }
    
    // Wait for all threads to complete
    for (auto& t : threads) {
        t.join();
    }
    
    // Record end time
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    
    // Calculate per-thread averages and aggregate
    std::chrono::nanoseconds totalThreadTime(0);
    for (const auto& threadTime : threadTimes) {
        totalThreadTime += threadTime;
    }
    auto avgThreadTime = totalThreadTime / numThreads;
    auto avgPerThreadInsertion = avgThreadTime.count() / static_cast<double>(elementsPerThread);
    auto avgWallClockInsertion = elapsed.count() / static_cast<double>(numElements);
    
    // Log the time taken
    std::cout << "Inserted " << numElements << " elements using " << numThreads << " threads in " 
              << elapsed.count() << " ns (" 
              << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (per thread): " << avgPerThreadInsertion << " ns ("
              << avgPerThreadInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (wall-clock): " << avgWallClockInsertion << " ns ("
              << avgWallClockInsertion / 1000.0 << " microseconds)" << std::endl;
}

// Like TestTRLMap but multi-level: values sampled by JSON weights and per-level [valueMin, valueMax].
// Pre-generates keys/values like TestTRLMapGetMultiLevel; logs VmRSS/malloc after pregen and after inserts.
// If levelLoadWidenThreshold > 0, starts the single background widen worker (see TRLMap::StartLevelLoadWorkers).
void TestTRLMapMultiLevel(int numThreads, int numElements,
                          const std::vector<axiom::TRLMap::LevelConfig>& levelCfgs,
                          const std::vector<uint32_t>& weights, double levelLoadWidenThreshold, int levelLoadPollMs,
                          std::optional<uint64_t> seed = std::nullopt,
                          bool streamKeys = false,
                          int64_t fpProbes = 0,
                          bool replenishTest = false,
                          bool crossCompactTest = false) {
    const uint64_t kInsertProgressInterval =
        (static_cast<uint64_t>(numElements) >= 100000000ull) ? 10000000ull : 100000ull;

    if (levelCfgs.size() != weights.size() || levelCfgs.empty()) {
        std::cerr << "Error: levels and weights must be non-empty and same length" << std::endl;
        return;
    }
    // Streamed values are drawn uniformly over [vminAll, vmaxAll]; assumes the
    // level value ranges are contiguous (true for all test configs).
    uint16_t vminAll = 0xFFFF, vmaxAll = 0;
    for (const auto& c : levelCfgs) {
        vminAll = std::min(vminAll, c.valueMin);
        vmaxAll = std::max(vmaxAll, c.valueMax);
    }
    const uint32_t valueSpan = static_cast<uint32_t>(vmaxAll - vminAll) + 1;
    uint64_t wsum = 0;
    for (uint32_t w : weights) wsum += w;
    if (wsum == 0) {
        std::cerr << "Error: sum of weights must be > 0" << std::endl;
        return;
    }

    std::cout << "=== TRLMap Insertion Test (multi-level) ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Total elements: " << numElements << std::endl;
    std::cout << "Levels: " << levelCfgs.size() << std::endl;
    for (size_t i = 0; i < levelCfgs.size(); i++) {
        const auto& c = levelCfgs[i];
        std::cout << "  [" << i << "] bsp=" << static_cast<int>(c.bitSpacePower)
                  << " la=" << static_cast<int>(c.lookaheadBits)
                  << " vb=" << static_cast<int>(c.valueBits)
                  << " range=[" << c.valueMin << "," << c.valueMax << "] weight=" << weights[i] << std::endl;
    }
    if (levelLoadWidenThreshold > 0.0) {
        std::cout << "Level-load workers: widen_threshold=" << levelLoadWidenThreshold;
        if (levelLoadWidenThreshold <= 1.0) {
            std::cout << " (legacy: avg packed entries/chunk > threshold * kTrlSlotsPerChunk)";
        } else {
            std::cout << " (avg packed bits per bitmap slot > threshold; typical ~6-8)";
        }
        std::cout << " poll_ms=" << levelLoadPollMs << std::endl;
    } else {
        std::cout << "Level-load workers: disabled (threshold <= 0)" << std::endl;
    }

    std::mt19937 rng;
    if (seed.has_value()) {
        rng.seed(seed.value());
        std::cout << "Using seed: " << seed.value() << std::endl;
    } else {
        std::random_device rd;
        rng.seed(rd());
        std::cout << "Using random seed" << std::endl;
    }

    std::vector<double> wdouble(weights.begin(), weights.end());
    std::discrete_distribution<int> levelDist(wdouble.begin(), wdouble.end());

    std::uniform_int_distribution<int> keyLenDist(24, 40);
    std::uniform_int_distribution<int> valueLenDist(16, 256);
    std::uniform_int_distribution<uint8_t> byteDist(0, 255);

    std::cout << std::endl << "=== Pre-generating Data ===" << std::endl;
    struct KeyValuePair {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KeyValuePair> pairs;
    if (!streamKeys) {
        auto pregenStart = std::chrono::high_resolution_clock::now();
        pairs.resize(static_cast<size_t>(numElements));
        for (int i = 0; i < numElements; i++) {
            int keyLen = keyLenDist(rng);
            pairs[static_cast<size_t>(i)].key.resize(keyLen);
            for (int j = 0; j < keyLen; j++) {
                pairs[static_cast<size_t>(i)].key[j] = byteDist(rng);
            }
            int valueLen = valueLenDist(rng);
            for (int j = 0; j < valueLen; j++) (void)byteDist(rng);
            int li = levelDist(rng);
            const auto& c = levelCfgs[static_cast<size_t>(li)];
            std::uniform_int_distribution<int> vdist(static_cast<int>(c.valueMin), static_cast<int>(c.valueMax));
            pairs[static_cast<size_t>(i)].value = static_cast<uint16_t>(vdist(rng));
        }
        auto pregenEnd = std::chrono::high_resolution_clock::now();
        auto pregenElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(pregenEnd - pregenStart);
        std::cout << "Pre-generated " << numElements << " (key, value) pairs in "
                  << pregenElapsed.count() / 1000000.0 << " ms" << std::endl;
    } else {
        std::cout << "Pre-generation skipped (--stream-keys: distinct 8-byte keys derived "
                     "from the index at insert time; RSS baseline below is a near-empty process)"
                  << std::endl;
    }

    long long kb_mem_after_pregen = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_pregen)) {
        std::cout << "[process VmRSS] after pregenerating keys/values (no TRLMap yet): " << kb_mem_after_pregen
                  << " kB (~" << (kb_mem_after_pregen / 1024.0) << " MiB)" << std::endl;
    } else {
        std::cout << "[process VmRSS] after pregenerating keys/values: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after pregenerating keys/values (no TRLMap yet)");

    axiom::TRLMap trlMap(levelCfgs);
    if (levelLoadWidenThreshold > 0.0) {
        trlMap.StartLevelLoadWorkers(levelLoadWidenThreshold, std::chrono::milliseconds(levelLoadPollMs));
    }

    std::cout << std::endl << "=== Insertion Phase ===" << std::endl;
    std::cout << "Progress log every " << kInsertProgressInterval << " entries inserted." << std::endl;

    const size_t numElementsU = static_cast<size_t>(numElements);
    std::atomic<uint64_t> global_inserted{0};
    std::mutex progress_log_mutex;

    auto start = std::chrono::high_resolution_clock::now();
    std::vector<std::chrono::nanoseconds> threadTimes(static_cast<size_t>(numThreads));
    std::mutex timesMutex;
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            const size_t begin =
                (static_cast<size_t>(threadID) * numElementsU) / static_cast<size_t>(numThreads);
            const size_t end =
                (static_cast<size_t>(threadID + 1) * numElementsU) / static_cast<size_t>(numThreads);
            auto threadStart = std::chrono::high_resolution_clock::now();
            const uint64_t seedMix = seed.value_or(0x1234567890ABCDEFull);
            for (size_t i = begin; i < end; i++) {
                if (streamKeys) {
                    // Bijective affine mix of the index → distinct 8-byte keys;
                    // TRLMap hashes with XXH3, so these distribute uniformly.
                    const uint64_t kbuf =
                        (static_cast<uint64_t>(i) + seedMix) * 0x9E3779B97F4A7C15ull;
                    const uint64_t vm = kbuf ^ (kbuf >> 32);
                    uint16_t value =
                        static_cast<uint16_t>(vminAll + static_cast<uint16_t>(vm % valueSpan));
                    if (crossCompactTest) {
                        // Confine inserts to level 0's buckets; the cross-compact
                        // cycle moves every key to level 1.
                        const auto& c0 = levelCfgs[0];
                        const uint16_t r0 = static_cast<uint16_t>(c0.valueMax - c0.valueMin + 1);
                        value = static_cast<uint16_t>(c0.valueMin + (value % r0));
                    } else if (replenishTest) {
                        // Confine inserts to each level's lower-half buckets so the
                        // upper half stays fresh for the replenish/compact cycle.
                        for (const auto& c : levelCfgs) {
                            if (value >= c.valueMin && value <= c.valueMax) {
                                const uint16_t half =
                                    static_cast<uint16_t>((c.valueMax - c.valueMin + 1) / 2);
                                value = static_cast<uint16_t>(
                                    c.valueMin + ((value - c.valueMin) % half));
                                break;
                            }
                        }
                    }
                    trlMap.Put(reinterpret_cast<const uint8_t*>(&kbuf), sizeof(kbuf), value);
                } else {
                    trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
                }
                uint64_t n = global_inserted.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n % kInsertProgressInterval == 0) {
                    std::lock_guard<std::mutex> lk(progress_log_mutex);
                    std::cout << "[insert progress] " << n << " / " << numElements << " entries inserted" << std::endl;
                }
            }
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            std::lock_guard<std::mutex> lock(timesMutex);
            threadTimes[static_cast<size_t>(threadID)] = threadElapsed;
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);

    long long kb_mem_after_inserts = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_inserts)) {
        std::cout << "[process VmRSS] after all insertions (TRLMap populated): " << kb_mem_after_inserts << " kB (~"
                  << (kb_mem_after_inserts / 1024.0) << " MiB)" << std::endl;
        if (kb_mem_after_pregen >= 0) {
            const long long delta = kb_mem_after_inserts - kb_mem_after_pregen;
            std::cout << "[process VmRSS] delta (after insertions - after pregen): " << delta << " kB (~"
                      << (delta / 1024.0) << " MiB) — includes empty TRLMap shell + inserted data vs pregen-only"
                      << std::endl;
        }
    } else {
        std::cout << "[process VmRSS] after all insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after all insertions (TRLMap populated)");
    rinne_dump_pool_stats();  // Rinne pool committed-page breakdown while the structure is live
    {
        const uint64_t cap = trlMap.GetTotalEntriesCapacityBytes();
        std::cout << "[TRLMap live] entries buffers allocated (allocator block bytes): "
                  << cap << " B (~" << (cap / (1024.0 * 1024.0)) << " MiB)" << std::endl;
    }

    // In-practice false-positive measurement through the real Get path.
    // Probe keys are 16-byte random — disjoint by length from both the
    // 8-byte streamed keys and the 24-40-byte pregenerated keys — so every
    // value any probe returns is a false hit by construction.
    auto runFpProbe = [&](const char* tag) {
        const auto layouts = trlMap.GetLevelLayout();
        // Effective K uses the registry's minimum valid width, not the field
        // width — widths degrade with widens and replenish via compaction.
        const uint32_t K = layouts.empty()
            ? 0 : static_cast<uint32_t>(layouts[0].cfg.bitSpacePower) +
                  static_cast<uint32_t>(layouts[0].minValueWidth);
        std::cout << std::endl << "=== FP probe phase (" << tag << "): " << fpProbes
                  << " never-inserted keys (K=" << K << ") ===" << std::endl;
        for (const auto& ll : layouts) {
            std::cout << "  [" << ll.levelIdx << "] bsp=" << static_cast<int>(ll.cfg.bitSpacePower)
                      << " widths=[" << static_cast<int>(ll.minValueWidth) << ","
                      << static_cast<int>(ll.maxValueWidth) << "]" << std::endl;
        }
        std::mt19937_64 prng(seed.value_or(12345) ^ 0xF00DF00DDEADBEEFULL);
        uint64_t totalFalseHits = 0, probesWithHit = 0;
        uint8_t kb[16];
        for (int64_t j = 0; j < fpProbes; ++j) {
            const uint64_t a = prng(), b = prng();
            std::memcpy(kb, &a, 8);
            std::memcpy(kb + 8, &b, 8);
            const auto v = trlMap.Get(kb, sizeof(kb));
            totalFalseHits += v.size();
            if (!v.empty()) probesWithHit++;
        }
        const double avgFalse = static_cast<double>(totalFalseHits) / static_cast<double>(fpProbes);
        const double hitPct = 100.0 * static_cast<double>(probesWithHit) / static_cast<double>(fpProbes);
        const double predicted = (K > 0 && K < 64)
            ? static_cast<double>(numElements) / static_cast<double>(1ULL << K) : 0.0;
        std::cout << "[FP:" << tag << "] measured avg false values per query: " << avgFalse << std::endl;
        std::cout << "[FP:" << tag << "] measured % queries with >=1 false hit: " << hitPct << "%" << std::endl;
        std::cout << "[FP:" << tag << "] analytic prediction (n/2^K): " << predicted << std::endl;
    };

    const bool rewriteCycle = replenishTest || crossCompactTest;
    if (fpProbes > 0) {
        trlMap.StopLevelLoadWorkers();  // settle the layout for a clean number
        runFpProbe(rewriteCycle ? "pre-replenish" : "final");
    }

    if (rewriteCycle && fpProbes > 0) {
        // Simulate the compaction regeneration cycle: every key moves from its
        // lower-half bucket to the corresponding fresh upper-half bucket in the
        // same level. NotifyBucketCreated replenishes each target bucket's
        // width (contract holds: upper-half values carry no live entries), and
        // Compact rewrites each key's entry with full-width lookahead.
        std::cout << std::endl << "=== Replenish phase: notify + compact-rewrite all keys ("
                  << (crossCompactTest ? "cross-level" : "same-level") << ") ===" << std::endl;
        if (levelLoadWidenThreshold > 0.0) {
            // Keep the widen worker alive during the rewrite: the destination
            // level must widen as it fills or its chunks balloon and every
            // insert pays a quadratic positional scan (production behavior is
            // compaction and widening running concurrently).
            trlMap.StartLevelLoadWorkers(levelLoadWidenThreshold,
                                         std::chrono::milliseconds(levelLoadPollMs));
        }
        if (crossCompactTest) {
            const auto& c1 = levelCfgs[1];
            for (uint16_t v = c1.valueMin; v <= c1.valueMax; ++v) {
                trlMap.NotifyBucketCreated(v);
            }
        } else {
            for (const auto& c : levelCfgs) {
                const uint16_t half = static_cast<uint16_t>((c.valueMax - c.valueMin + 1) / 2);
                for (uint16_t v = c.valueMin + half; v <= c.valueMax; ++v) {
                    trlMap.NotifyBucketCreated(v);
                }
            }
        }
        const auto t0 = std::chrono::high_resolution_clock::now();
        const uint64_t seedMix = seed.value_or(0x1234567890ABCDEFull);
        for (size_t i = 0; i < static_cast<size_t>(numElements); ++i) {
            const uint64_t kbuf = (static_cast<uint64_t>(i) + seedMix) * 0x9E3779B97F4A7C15ull;
            const uint64_t vm = kbuf ^ (kbuf >> 32);
            const uint16_t vBase =
                static_cast<uint16_t>(vminAll + static_cast<uint16_t>(vm % valueSpan));
            uint16_t vLow, vNew;
            if (crossCompactTest) {
                const auto& c0 = levelCfgs[0];
                const auto& c1 = levelCfgs[1];
                const uint16_t r0 = static_cast<uint16_t>(c0.valueMax - c0.valueMin + 1);
                const uint16_t r1 = static_cast<uint16_t>(c1.valueMax - c1.valueMin + 1);
                vLow = static_cast<uint16_t>(c0.valueMin + (vBase % r0));
                vNew = static_cast<uint16_t>(c1.valueMin + ((vLow - c0.valueMin) % r1));
            } else {
                uint16_t lvlMin = 0, lvlRange = 0;
                for (const auto& c : levelCfgs) {
                    if (vBase >= c.valueMin && vBase <= c.valueMax) {
                        lvlMin = c.valueMin;
                        lvlRange = static_cast<uint16_t>(c.valueMax - c.valueMin + 1);
                        break;
                    }
                }
                const uint16_t half = static_cast<uint16_t>(lvlRange / 2);
                vLow = static_cast<uint16_t>(lvlMin + ((vBase - lvlMin) % half));
                vNew = static_cast<uint16_t>(vLow + half);
            }
            trlMap.Compact(reinterpret_cast<const uint8_t*>(&kbuf), sizeof(kbuf), vNew, {vLow});
        }
        const auto t1 = std::chrono::high_resolution_clock::now();
        std::cout << "[replenish] compact-rewrote " << numElements << " keys in "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count()
                  << " ms" << std::endl;
        trlMap.StopLevelLoadWorkers();  // settle again for the post probe
        runFpProbe("post-replenish");

        // Positive verification: every key must resolve to its NEW bucket and
        // never its old one (all old buckets are fully drained, so an old
        // value in any Get result is a hard failure, not an FP).
        uint64_t vfail_missing = 0, vfail_stale = 0;
        for (size_t i = 0; i < static_cast<size_t>(numElements); ++i) {
            const uint64_t kbuf = (static_cast<uint64_t>(i) + seedMix) * 0x9E3779B97F4A7C15ull;
            const uint64_t vm = kbuf ^ (kbuf >> 32);
            const uint16_t vBase =
                static_cast<uint16_t>(vminAll + static_cast<uint16_t>(vm % valueSpan));
            uint16_t vLow, vNew;
            if (crossCompactTest) {
                const auto& c0 = levelCfgs[0];
                const auto& c1 = levelCfgs[1];
                const uint16_t r0 = static_cast<uint16_t>(c0.valueMax - c0.valueMin + 1);
                const uint16_t r1 = static_cast<uint16_t>(c1.valueMax - c1.valueMin + 1);
                vLow = static_cast<uint16_t>(c0.valueMin + (vBase % r0));
                vNew = static_cast<uint16_t>(c1.valueMin + ((vLow - c0.valueMin) % r1));
            } else {
                uint16_t lvlMin = 0, lvlRange = 0;
                for (const auto& c : levelCfgs) {
                    if (vBase >= c.valueMin && vBase <= c.valueMax) {
                        lvlMin = c.valueMin;
                        lvlRange = static_cast<uint16_t>(c.valueMax - c.valueMin + 1);
                        break;
                    }
                }
                const uint16_t half = static_cast<uint16_t>(lvlRange / 2);
                vLow = static_cast<uint16_t>(lvlMin + ((vBase - lvlMin) % half));
                vNew = static_cast<uint16_t>(vLow + half);
            }
            const auto got = trlMap.Get(reinterpret_cast<const uint8_t*>(&kbuf), sizeof(kbuf));
            bool hasNew = false, hasOld = false;
            for (uint16_t g : got) {
                if (g == vNew) hasNew = true;
                if (g == vLow) hasOld = true;
            }
            if (!hasNew) vfail_missing++;
            if (hasOld) vfail_stale++;
        }
        std::cout << "[verify] keys missing their new bucket: " << vfail_missing << std::endl;
        std::cout << "[verify] keys still returning old bucket: " << vfail_stale << std::endl;
        std::cout << ((vfail_missing == 0 && vfail_stale == 0)
                      ? "[verify] REWRITE VERIFICATION PASSED"
                      : "[verify] REWRITE VERIFICATION FAILED") << std::endl;
    }

    std::chrono::nanoseconds totalThreadTime(0);
    for (const auto& threadTime : threadTimes) {
        totalThreadTime += threadTime;
    }
    const double insertsPerThread =
        numThreads > 0 ? static_cast<double>(numElements) / static_cast<double>(numThreads) : 0.0;
    auto avgThreadTime = numThreads > 0 ? totalThreadTime / numThreads : std::chrono::nanoseconds(0);
    auto avgPerThreadInsertion =
        insertsPerThread > 0 ? avgThreadTime.count() / insertsPerThread : 0.0;
    auto avgWallClockInsertion =
        numElements > 0 ? elapsed.count() / static_cast<double>(numElements) : 0.0;

    std::cout << "Inserted " << numElements << " elements using " << numThreads << " threads in "
              << elapsed.count() << " ns (" << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (per thread): " << avgPerThreadInsertion << " ns ("
              << avgPerThreadInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (wall-clock): " << avgWallClockInsertion << " ns ("
              << avgWallClockInsertion / 1000.0 << " microseconds)" << std::endl;

    // Stop background widen worker so layout and packed-entry counters are stable for reporting.
    trlMap.StopLevelLoadWorkers();

    const std::vector<axiom::TRLMap::LevelLayout> layouts = trlMap.GetLevelLayout();
    std::cout << std::endl << "=== Level info (after insertions) ===" << std::endl;
    std::cout << std::fixed << std::setprecision(4);
    uint64_t total_chunks_all = 0;
    uint64_t total_packed_all = 0;
    for (const auto& ll : layouts) {
        const uint64_t packed = trlMap.GetLevelPackedEntryCount(ll.levelIdx);
        total_chunks_all += ll.chunkCount;
        total_packed_all += packed;
        const bool pending = trlMap.LevelHasPendingShift(ll.levelIdx);
        std::cout << "  [" << ll.levelIdx << "] bitSpacePower=" << static_cast<int>(ll.cfg.bitSpacePower)
                  << " lookaheadBits=" << static_cast<int>(ll.cfg.lookaheadBits)
                  << " valueBits=" << static_cast<int>(ll.cfg.valueBits)
                  << " value_range=[" << ll.cfg.valueMin << "," << ll.cfg.valueMax << "]" << std::endl;
        std::cout << "      baseSlot=" << ll.baseSlot << " slotCount=" << ll.slotCount
                  << " baseChunk=" << ll.baseChunk << " chunkCount=" << ll.chunkCount
                  << " bitsPerEntry=" << ll.bitsPerEntry << std::endl;
        std::cout << "      packed_entries=" << packed << " pending_widen=" << (pending ? "yes" : "no")
                  << std::endl;
    }

    std::cout << std::endl << "=== Chunk fullness (packed entries vs slot capacity; kTrlSlotsPerChunk="
              << axiom::kTrlSlotsPerChunk << ") ===" << std::endl;
    std::cout << "  (fullness = packed_entries / slot_capacity; bits/slot = fullness * bitsPerEntry.)"
              << std::endl;
    for (const auto& ll : layouts) {
        const uint64_t packed = trlMap.GetLevelPackedEntryCount(ll.levelIdx);
        const uint64_t cap_slots = ll.chunkCount * static_cast<uint64_t>(axiom::kTrlSlotsPerChunk);
        const double avg_per_chunk =
            ll.chunkCount > 0 ? static_cast<double>(packed) / static_cast<double>(ll.chunkCount) : 0.0;
        const double fullness =
            cap_slots > 0 ? static_cast<double>(packed) / static_cast<double>(cap_slots) : 0.0;
        const double bits_per_slot = fullness * static_cast<double>(ll.bitsPerEntry);
        std::cout << "  [" << ll.levelIdx << "] chunks=" << ll.chunkCount << " slot_capacity=" << cap_slots
                  << " packed_entries=" << packed << " avg_packed_per_chunk=" << avg_per_chunk
                  << " fullness=" << fullness << " (" << (fullness * 100.0) << "%)"
                  << " bits_per_slot=" << bits_per_slot << std::endl;
    }
    const uint64_t global_cap = total_chunks_all * static_cast<uint64_t>(axiom::kTrlSlotsPerChunk);
    const double global_avg_chunk =
        total_chunks_all > 0 ? static_cast<double>(total_packed_all) / static_cast<double>(total_chunks_all)
                               : 0.0;
    const double global_fullness =
        global_cap > 0 ? static_cast<double>(total_packed_all) / static_cast<double>(global_cap) : 0.0;
    std::cout << "  [all] total_chunks=" << total_chunks_all << " slot_capacity=" << global_cap
              << " packed_entries=" << total_packed_all << " avg_packed_per_chunk=" << global_avg_chunk
              << " fullness=" << global_fullness << " (" << (global_fullness * 100.0) << "%)" << std::endl;
}

// Timed Get phase: sequential if getThreads <= 1; otherwise partition key indices across threads (each index written once).
// If allResults is nullptr, Get return values are discarded (benchmark-only; avoids N vectors of results).
// Returns { wall_clock_duration, per_thread_durations } (per_thread empty when getThreads <= 1).
static std::pair<std::chrono::nanoseconds, std::vector<std::chrono::nanoseconds>> TimedTRLMapGetPhase(
    axiom::TRLMap& trlMap,
    const std::vector<const std::vector<uint8_t>*>& keysToGet,
    std::vector<std::vector<uint16_t>>* allResults,
    int getThreads) {
    const size_t totalKeys = keysToGet.size();
    std::vector<std::chrono::nanoseconds> perThread;
    if (getThreads > 1) {
        perThread.resize(static_cast<size_t>(getThreads));
    }
    auto do_get = [&](size_t i) {
        std::vector<uint16_t> r = trlMap.Get(keysToGet[i]->data(), keysToGet[i]->size());
        if (allResults != nullptr) {
            (*allResults)[i] = std::move(r);
        }
    };
    PerfEnable();
    const auto wall0 = std::chrono::high_resolution_clock::now();
    if (getThreads <= 1) {
        for (size_t i = 0; i < totalKeys; i++) {
            do_get(i);
        }
    } else {
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(getThreads));
        for (int t = 0; t < getThreads; t++) {
            workers.emplace_back([&, t]() {
                const auto t0 = std::chrono::high_resolution_clock::now();
                // Use 64-bit partition math: (t * totalKeys) can exceed 32-bit (e.g. 5 * 490M).
                const size_t begin = (static_cast<size_t>(t) * totalKeys) / static_cast<size_t>(getThreads);
                const size_t end = (static_cast<size_t>(t + 1) * totalKeys) / static_cast<size_t>(getThreads);
                for (size_t i = begin; i < end; i++) {
                    do_get(i);
                }
                perThread[static_cast<size_t>(t)] = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::high_resolution_clock::now() - t0);
            });
        }
        for (auto& w : workers) {
            w.join();
        }
    }
    const auto wall1 = std::chrono::high_resolution_clock::now();
    PerfDisable();
    const auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(wall1 - wall0);
    return {wall, perThread};
}

// Multi-level TRLMap Get test: sample a level using weights, then uniform value in that level's [valueMin, valueMax].
void TestTRLMapGetMultiLevel(const std::vector<axiom::TRLMap::LevelConfig>& levelCfgs,
                             const std::vector<uint32_t>& weights,
                             int numInsertions,
                             std::optional<uint64_t> seed = std::nullopt,
                             int getThreads = 1,
                             bool verifyWithRefMap = true,
                             double widenFillRatio = 0.0,
                             int widenPollMs = 100) {
    if (levelCfgs.size() != weights.size() || levelCfgs.empty()) {
        std::cerr << "Error: levels and weights must be non-empty and same length" << std::endl;
        return;
    }
    uint64_t wsum = 0;
    for (uint32_t w : weights) wsum += w;
    if (wsum == 0) {
        std::cerr << "Error: sum of weights must be > 0" << std::endl;
        return;
    }

    std::cout << "=== TRLMap Get Test Harness (multi-level) ===" << std::endl;
    std::cout << "Levels: " << levelCfgs.size() << std::endl;
    for (size_t i = 0; i < levelCfgs.size(); i++) {
        const auto& c = levelCfgs[i];
        std::cout << "  [" << i << "] bsp=" << static_cast<int>(c.bitSpacePower)
                  << " la=" << static_cast<int>(c.lookaheadBits)
                  << " vb=" << static_cast<int>(c.valueBits)
                  << " range=[" << c.valueMin << "," << c.valueMax << "] weight=" << weights[i] << std::endl;
    }
    std::cout << "Number of insertions: " << numInsertions << std::endl;
    std::cout << "Get threads: " << getThreads << std::endl;
    if (!verifyWithRefMap) {
        std::cout << "Mode: --no-verify (no reference map; one Get per insertion in order; results discarded)"
                  << std::endl;
    }

    std::mt19937 rng;
    if (seed.has_value()) {
        rng.seed(seed.value());
        std::cout << "Using seed: " << seed.value() << std::endl;
    } else {
        std::random_device rd;
        rng.seed(rd());
        std::cout << "Using random seed" << std::endl;
    }

    std::vector<double> wdouble(weights.begin(), weights.end());
    std::discrete_distribution<int> levelDist(wdouble.begin(), wdouble.end());

    std::uniform_int_distribution<int> keyLenDist(24, 40);
    std::uniform_int_distribution<int> valueLenDist(16, 256);
    std::uniform_int_distribution<uint8_t> byteDist(0, 255);

    std::cout << std::endl << "=== Pre-generating Data ===" << std::endl;
    auto pregenStart = std::chrono::high_resolution_clock::now();
    struct KeyValuePair {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KeyValuePair> pairs(numInsertions);
    for (int i = 0; i < numInsertions; i++) {
        int keyLen = keyLenDist(rng);
        pairs[i].key.resize(keyLen);
        for (int j = 0; j < keyLen; j++) {
            pairs[i].key[j] = byteDist(rng);
        }
        int valueLen = valueLenDist(rng);
        for (int j = 0; j < valueLen; j++) (void)byteDist(rng);
        int li = levelDist(rng);
        const auto& c = levelCfgs[static_cast<size_t>(li)];
        std::uniform_int_distribution<int> vdist(static_cast<int>(c.valueMin), static_cast<int>(c.valueMax));
        pairs[i].value = static_cast<uint16_t>(vdist(rng));
    }
    auto pregenEnd = std::chrono::high_resolution_clock::now();
    auto pregenElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(pregenEnd - pregenStart);
    std::cout << "Pre-generated " << numInsertions << " (key, value) pairs in "
              << pregenElapsed.count() / 1000000.0 << " ms" << std::endl;

    long long kb_mem_after_pregen = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_pregen)) {
        std::cout << "[process VmRSS] after pregenerating keys/values (no TRLMap yet): " << kb_mem_after_pregen
                  << " kB (~" << (kb_mem_after_pregen / 1024.0) << " MiB)" << std::endl;
    } else {
        std::cout << "[process VmRSS] after pregenerating keys/values: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after pregenerating keys/values (no TRLMap yet)");

    axiom::TRLMap trlMap(levelCfgs);
    if (widenFillRatio > 0.0) {
        // Widen worker stays live through the Get and verification phases so
        // verified Gets race in-flight migrations — the strongest correctness
        // coverage for the migration path.
        trlMap.StartLevelLoadWorkers(widenFillRatio, std::chrono::milliseconds(widenPollMs));
        std::cout << "Level-load workers: widen_threshold=" << widenFillRatio
                  << " poll_ms=" << widenPollMs << " (live during gets/verification)" << std::endl;
    }

    int warmupCount = numInsertions / 2;
    int timedCount = numInsertions - warmupCount;

    std::cout << std::endl << "=== Insertion Phase ===" << std::endl;
    std::cout << "Warmup insertions: " << warmupCount << " (untimed)" << std::endl;
    std::cout << "Timed insertions:  " << timedCount << std::endl;

    for (int i = 0; i < warmupCount; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }

    long long kb_mem_after_warmup = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_warmup)) {
        std::cout << "[process VmRSS] after warmup insertions only (TRLMap partial): " << kb_mem_after_warmup
                  << " kB (~" << (kb_mem_after_warmup / 1024.0) << " MiB)" << std::endl;
        if (kb_mem_after_pregen >= 0) {
            const long long d_warm = kb_mem_after_warmup - kb_mem_after_pregen;
            std::cout << "[process VmRSS] delta (after warmup - after pregen): " << d_warm << " kB (~"
                      << (d_warm / 1024.0) << " MiB)" << std::endl;
        }
    } else {
        std::cout << "[process VmRSS] after warmup insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after warmup insertions only");

    PerfEnable();
    auto insertStart = std::chrono::high_resolution_clock::now();

    for (int i = warmupCount; i < numInsertions; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }

    auto insertEnd = std::chrono::high_resolution_clock::now();
    PerfDisable();
    auto insertElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(insertEnd - insertStart);

    long long kb_mem_after_inserts = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_inserts)) {
        std::cout << "[process VmRSS] after all insertions (TRLMap populated): " << kb_mem_after_inserts << " kB (~"
                  << (kb_mem_after_inserts / 1024.0) << " MiB)" << std::endl;
        if (kb_mem_after_pregen >= 0) {
            const long long delta = kb_mem_after_inserts - kb_mem_after_pregen;
            std::cout << "[process VmRSS] delta (after insertions - after pregen): " << delta << " kB (~"
                      << (delta / 1024.0) << " MiB) — includes empty TRLMap shell + inserted data vs pregen-only"
                      << std::endl;
        }
        if (kb_mem_after_warmup >= 0) {
            const long long d_timed = kb_mem_after_inserts - kb_mem_after_warmup;
            std::cout << "[process VmRSS] delta (timed insertions only; after all - after warmup): " << d_timed
                      << " kB (~" << (d_timed / 1024.0) << " MiB)" << std::endl;
        }
    } else {
        std::cout << "[process VmRSS] after all insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after all insertions (TRLMap populated)");

    std::map<std::vector<uint8_t>, std::set<uint16_t>> referenceMap;
    if (verifyWithRefMap) {
        auto refmapStart = std::chrono::high_resolution_clock::now();
        for (int i = 0; i < numInsertions; i++) {
            referenceMap[pairs[i].key].insert(pairs[i].value);
        }
        auto refmapEnd = std::chrono::high_resolution_clock::now();
        auto refmapElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(refmapEnd - refmapStart);
        std::cout << "Built reference map in " << refmapElapsed.count() / 1000000.0 << " ms" << std::endl;
    } else {
        std::cout << "Skipping reference map (--no-verify)." << std::endl;
    }

    std::cout << "Inserted " << numInsertions << " total (" << timedCount << " timed) in "
              << insertElapsed.count() << " ns (" << insertElapsed.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (timed): "
              << (insertElapsed.count() / static_cast<double>(timedCount)) << " ns" << std::endl;
    if (verifyWithRefMap) {
        std::cout << "Unique keys: " << referenceMap.size() << std::endl;
    } else {
        std::cout << "Unique keys: (not computed in --no-verify mode)" << std::endl;
    }

    std::cout << std::endl << "=== Chunk Dump After Insertions (chunk 0) ===" << std::endl;
    trlMap.DumpChunk(0);
    std::cout << std::endl;

    std::vector<const std::vector<uint8_t>*> keysToGet;
    size_t totalKeys = 0;
    if (verifyWithRefMap) {
        keysToGet.reserve(referenceMap.size());
        for (const auto& [key, values] : referenceMap) {
            keysToGet.push_back(&key);
        }
        totalKeys = keysToGet.size();
    } else {
        keysToGet.reserve(static_cast<size_t>(numInsertions));
        for (int i = 0; i < numInsertions; i++) {
            keysToGet.push_back(&pairs[static_cast<size_t>(i)].key);
        }
        totalKeys = static_cast<size_t>(numInsertions);
    }

    std::cout << std::endl << "=== Get Phase ===" << std::endl;
    if (!verifyWithRefMap) {
        std::cout << "(" << totalKeys << " Gets; return values discarded)" << std::endl;
    }
    std::vector<std::vector<uint16_t>> allResults;
    std::vector<std::vector<uint16_t>>* resultsPtr = nullptr;
    if (verifyWithRefMap) {
        allResults.resize(totalKeys);
        resultsPtr = &allResults;
    }
    const auto [testElapsed, perThreadGetTimes] = TimedTRLMapGetPhase(trlMap, keysToGet, resultsPtr, getThreads);

    std::cout << "Get phase wall time: " << testElapsed.count() << " ns (" << testElapsed.count() / 1000000.0
              << " ms)" << std::endl;
    if (totalKeys > 0) {
        std::cout << "Average wall ns per Get (total_keys / wall): "
                  << (testElapsed.count() / static_cast<double>(totalKeys)) << " ns" << std::endl;
    }
    if (getThreads > 1 && !perThreadGetTimes.empty()) {
        int64_t sumThreadNs = 0;
        for (int t = 0; t < getThreads; t++) {
            const size_t begin = (static_cast<size_t>(t) * totalKeys) / static_cast<size_t>(getThreads);
            const size_t end = (static_cast<size_t>(t + 1) * totalKeys) / static_cast<size_t>(getThreads);
            const size_t count = end - begin;
            const int64_t ns = perThreadGetTimes[static_cast<size_t>(t)].count();
            sumThreadNs += ns;
            std::cout << "  get thread " << t << ": " << count << " keys, " << ns << " ns wall (" << ns / 1000000.0
                      << " ms)";
            if (count > 0) {
                std::cout << ", " << (ns / static_cast<double>(count)) << " ns/Get in this slice";
            }
            std::cout << std::endl;
        }
        std::cout << "Sum of per-thread slice times: " << sumThreadNs << " ns (aggregate thread work)" << std::endl;
    }

    if (widenFillRatio > 0.0) {
        const auto layouts = trlMap.GetLevelLayout();
        std::cout << std::endl << "=== Layout after get phase (widens applied so far) ===" << std::endl;
        for (const auto& ll : layouts) {
            std::cout << "  [" << ll.levelIdx << "] bsp=" << static_cast<int>(ll.cfg.bitSpacePower)
                      << " la=" << static_cast<int>(ll.cfg.lookaheadBits)
                      << " chunks=" << ll.chunkCount << std::endl;
        }
    }

    if (verifyWithRefMap) {
        std::cout << std::endl << "=== Verification Phase ===" << std::endl;
        int passedKeys = 0;
        int failedKeys = 0;
        int totalExpectedValues = 0;
        int totalReturnedValues = 0;
        int missingValues = 0;

        int idx = 0;
        for (const auto& [key, expectedValues] : referenceMap) {
            totalExpectedValues += static_cast<int>(expectedValues.size());
            totalReturnedValues += static_cast<int>(allResults[static_cast<size_t>(idx)].size());

            std::set<uint16_t> returnedSet(allResults[idx].begin(), allResults[idx].end());

            bool allPresent = true;
            std::vector<uint16_t> missing;
            for (uint16_t expectedValue : expectedValues) {
                if (returnedSet.find(expectedValue) == returnedSet.end()) {
                    allPresent = false;
                    missing.push_back(expectedValue);
                }
            }

            if (allPresent) {
                passedKeys++;
            } else {
                failedKeys++;
                missingValues += static_cast<int>(missing.size());

                std::cout << "FAILED for key (length " << key.size() << "):" << std::endl;
                std::cout << "  Expected values: ";
                for (uint16_t v : expectedValues) {
                    std::cout << v << " ";
                }
                std::cout << std::endl;
                std::cout << "  Returned values: ";
                for (uint16_t v : allResults[idx]) {
                    std::cout << v << " ";
                }
                std::cout << std::endl;
                std::cout << "  Missing values: ";
                for (uint16_t v : missing) {
                    std::cout << v << " ";
                }
                std::cout << std::endl;
            }
            idx++;
        }

        std::cout << std::endl << "=== Test Results ===" << std::endl;
        std::cout << "Total keys tested: " << totalKeys << std::endl;
        std::cout << "Passed keys: " << passedKeys << " (" << (totalKeys ? (100.0 * passedKeys / totalKeys) : 0) << "%)"
                  << std::endl;
        std::cout << "Failed keys: " << failedKeys << " (" << (totalKeys ? (100.0 * failedKeys / totalKeys) : 0) << "%)"
                  << std::endl;
        std::cout << "Total expected values: " << totalExpectedValues << std::endl;
        std::cout << "Total returned values: " << totalReturnedValues << std::endl;
        std::cout << "Missing values: " << missingValues << std::endl;

        if (failedKeys == 0) {
            std::cout << std::endl << "All tests PASSED!" << std::endl;
        } else {
            std::cout << std::endl << "Some tests FAILED!" << std::endl;
        }
    } else {
        std::cout << std::endl << "Verification skipped (--no-verify). Get benchmark complete." << std::endl;
    }
    std::cout << "L0 log buffer size (bytes): " << trlMap.GetL0LogBufferSize() << std::endl;
}

void TestTRLMapGet(int bitSpacePower, int numInsertions, uint8_t lookaheadBits, uint16_t maxValue,
                   std::optional<uint64_t> seed = std::nullopt,
                   int getThreads = 1,
                   bool verifyWithRefMap = true) {
    std::cout << "=== TRLMap Get Test Harness ===" << std::endl;
    std::cout << "Bit space size: 2^" << bitSpacePower << " = " << (1ULL << bitSpacePower) << std::endl;
    std::cout << "Number of insertions: " << numInsertions << std::endl;
    std::cout << "Lookahead bits: " << static_cast<int>(lookaheadBits) << std::endl;
    std::cout << "Max value: " << maxValue << std::endl;
    std::cout << "Get threads: " << getThreads << std::endl;
    if (!verifyWithRefMap) {
        std::cout << "Mode: --no-verify (no reference map; one Get per insertion in order; results discarded)"
                  << std::endl;
    }

    // Initialize TRLMap
    uint64_t bitSpaceSize = 1ULL << bitSpacePower;
    // Calculate valueBits needed to represent maxValue (need at least ceil(log2(maxValue+1)) bits)
    uint8_t valueBits = 0;
    uint16_t temp = maxValue;
    while (temp > 0) {
        valueBits++;
        temp >>= 1;
    }
    if (valueBits == 0) valueBits = 1;  // At least 1 bit

    // Initialize RNG
    std::mt19937 rng;
    if (seed.has_value()) {
        rng.seed(seed.value());
        std::cout << "Using seed: " << seed.value() << std::endl;
    } else {
        std::random_device rd;
        rng.seed(rd());
        std::cout << "Using random seed" << std::endl;
    }
    
    std::uniform_int_distribution<int> keyLenDist(24, 40);
    std::uniform_int_distribution<int> valueLenDist(16, 256);  // pseudo DB value length (match integrated test)
    std::uniform_int_distribution<uint8_t> byteDist(0, 255);
    std::uniform_int_distribution<uint16_t> valueDist(1, maxValue);
    
    // Pre-generate all keys and values. RNG order: keyLen, keyBytes, valueLen, valueBytes (pseudo), value (actual)
    // so that keys align with integrated/persistence test for same seed.
    std::cout << std::endl << "=== Pre-generating Data ===" << std::endl;
    auto pregenStart = std::chrono::high_resolution_clock::now();
    struct KeyValuePair {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KeyValuePair> pairs(numInsertions);
    for (int i = 0; i < numInsertions; i++) {
        int keyLen = keyLenDist(rng);
        pairs[i].key.resize(keyLen);
        for (int j = 0; j < keyLen; j++) {
            pairs[i].key[j] = byteDist(rng);
        }
        int valueLen = valueLenDist(rng);
        for (int j = 0; j < valueLen; j++) (void) byteDist(rng);
        pairs[i].value = valueDist(rng);
    }
    auto pregenEnd = std::chrono::high_resolution_clock::now();
    auto pregenElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(pregenEnd - pregenStart);
    std::cout << "Pre-generated " << numInsertions << " (key, value) pairs in "
              << pregenElapsed.count() / 1000000.0 << " ms" << std::endl;

    long long kb_mem_after_pregen_sl = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_pregen_sl)) {
        std::cout << "[process VmRSS] after pregenerating keys/values (no TRLMap yet): " << kb_mem_after_pregen_sl
                  << " kB (~" << (kb_mem_after_pregen_sl / 1024.0) << " MiB)" << std::endl;
    } else {
        std::cout << "[process VmRSS] after pregenerating keys/values: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after pregenerating keys/values (no TRLMap yet)");

    axiom::TRLMap trlMap(bitSpaceSize, lookaheadBits, valueBits);

    // Insertion phase — warm up first, then time the last K insertions
    int warmupCount = numInsertions / 2;
    int timedCount = numInsertions - warmupCount;

    std::cout << std::endl << "=== Insertion Phase ===" << std::endl;
    std::cout << "Warmup insertions: " << warmupCount << " (untimed)" << std::endl;
    std::cout << "Timed insertions:  " << timedCount << std::endl;

    for (int i = 0; i < warmupCount; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }
    
    PerfEnable();
    auto insertStart = std::chrono::high_resolution_clock::now();
    
    for (int i = warmupCount; i < numInsertions; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }
    
    auto insertEnd = std::chrono::high_resolution_clock::now();
    PerfDisable();
    auto insertElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(insertEnd - insertStart);

    long long kb_mem_after_inserts_sl = -1;
    if (ReadLinuxVmRssKb(&kb_mem_after_inserts_sl)) {
        std::cout << "[process VmRSS] after all insertions (TRLMap populated): " << kb_mem_after_inserts_sl << " kB (~"
                  << (kb_mem_after_inserts_sl / 1024.0) << " MiB)" << std::endl;
        if (kb_mem_after_pregen_sl >= 0) {
            const long long delta = kb_mem_after_inserts_sl - kb_mem_after_pregen_sl;
            std::cout << "[process VmRSS] delta (after insertions - after pregen): " << delta << " kB (~"
                      << (delta / 1024.0) << " MiB) — includes empty TRLMap shell + inserted data vs pregen-only"
                      << std::endl;
        }
    } else {
        std::cout << "[process VmRSS] after all insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after all insertions (TRLMap populated)");

    std::map<std::vector<uint8_t>, std::set<uint16_t>> referenceMap;
    if (verifyWithRefMap) {
        auto refmapStart = std::chrono::high_resolution_clock::now();
        for (int i = 0; i < numInsertions; i++) {
            referenceMap[pairs[i].key].insert(pairs[i].value);
        }
        auto refmapEnd = std::chrono::high_resolution_clock::now();
        auto refmapElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(refmapEnd - refmapStart);
        std::cout << "Built reference map in " << refmapElapsed.count() / 1000000.0 << " ms" << std::endl;
    } else {
        std::cout << "Skipping reference map (--no-verify)." << std::endl;
    }

    std::cout << "Inserted " << numInsertions << " total (" << timedCount << " timed) in "
              << insertElapsed.count() << " ns ("
              << insertElapsed.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (timed): "
              << (insertElapsed.count() / static_cast<double>(timedCount)) << " ns" << std::endl;
    if (verifyWithRefMap) {
        std::cout << "Unique keys: " << referenceMap.size() << std::endl;
    } else {
        std::cout << "Unique keys: (not computed in --no-verify mode)" << std::endl;
    }

    // Dump chunk 0 to see what was actually stored
    std::cout << std::endl << "=== Chunk Dump After Insertions ===" << std::endl;
    trlMap.DumpChunk(0);
    std::cout << std::endl;

    std::vector<const std::vector<uint8_t>*> keysToGet;
    size_t totalKeys = 0;
    if (verifyWithRefMap) {
        keysToGet.reserve(referenceMap.size());
        for (const auto& [key, values] : referenceMap) {
            keysToGet.push_back(&key);
        }
        totalKeys = keysToGet.size();
    } else {
        keysToGet.reserve(static_cast<size_t>(numInsertions));
        for (int i = 0; i < numInsertions; i++) {
            keysToGet.push_back(&pairs[static_cast<size_t>(i)].key);
        }
        totalKeys = static_cast<size_t>(numInsertions);
    }

    // Get phase — time ONLY trlMap.Get() calls
    std::cout << std::endl << "=== Get Phase ===" << std::endl;
    if (!verifyWithRefMap) {
        std::cout << "(" << totalKeys << " Gets; return values discarded)" << std::endl;
    }
    std::vector<std::vector<uint16_t>> allResults;
    std::vector<std::vector<uint16_t>>* resultsPtr = nullptr;
    if (verifyWithRefMap) {
        allResults.resize(totalKeys);
        resultsPtr = &allResults;
    }
    const auto [testElapsed, perThreadGetTimes] = TimedTRLMapGetPhase(trlMap, keysToGet, resultsPtr, getThreads);

    std::cout << "Get phase wall time: " << testElapsed.count() << " ns (" << testElapsed.count() / 1000000.0
              << " ms)" << std::endl;
    if (totalKeys > 0) {
        std::cout << "Average wall ns per Get (total_keys / wall): "
                  << (testElapsed.count() / static_cast<double>(totalKeys)) << " ns" << std::endl;
    }
    if (getThreads > 1 && !perThreadGetTimes.empty()) {
        int64_t sumThreadNs = 0;
        for (int t = 0; t < getThreads; t++) {
            const size_t begin = (static_cast<size_t>(t) * totalKeys) / static_cast<size_t>(getThreads);
            const size_t end = (static_cast<size_t>(t + 1) * totalKeys) / static_cast<size_t>(getThreads);
            const size_t count = end - begin;
            const int64_t ns = perThreadGetTimes[static_cast<size_t>(t)].count();
            sumThreadNs += ns;
            std::cout << "  get thread " << t << ": " << count << " keys, " << ns << " ns wall (" << ns / 1000000.0
                      << " ms)";
            if (count > 0) {
                std::cout << ", " << (ns / static_cast<double>(count)) << " ns/Get in this slice";
            }
            std::cout << std::endl;
        }
        std::cout << "Sum of per-thread slice times: " << sumThreadNs << " ns (aggregate thread work)" << std::endl;
    }

    if (verifyWithRefMap) {
        std::cout << std::endl << "=== Verification Phase ===" << std::endl;
        int passedKeys = 0;
        int failedKeys = 0;
        int totalExpectedValues = 0;
        int totalReturnedValues = 0;
        int missingValues = 0;

        int idx = 0;
        for (const auto& [key, expectedValues] : referenceMap) {
            totalExpectedValues += static_cast<int>(expectedValues.size());
            totalReturnedValues += static_cast<int>(allResults[static_cast<size_t>(idx)].size());

            std::set<uint16_t> returnedSet(allResults[idx].begin(), allResults[idx].end());

            bool allPresent = true;
            std::vector<uint16_t> missing;
            for (uint16_t expectedValue : expectedValues) {
                if (returnedSet.find(expectedValue) == returnedSet.end()) {
                    allPresent = false;
                    missing.push_back(expectedValue);
                }
            }

            if (allPresent) {
                passedKeys++;
            } else {
                failedKeys++;
                missingValues += static_cast<int>(missing.size());

                std::cout << "FAILED for key (length " << key.size() << "):" << std::endl;
                std::cout << "  Expected values: ";
                for (uint16_t v : expectedValues) {
                    std::cout << v << " ";
                }
                std::cout << std::endl;
                std::cout << "  Returned values: ";
                for (uint16_t v : allResults[idx]) {
                    std::cout << v << " ";
                }
                std::cout << std::endl;
                std::cout << "  Missing values: ";
                for (uint16_t v : missing) {
                    std::cout << v << " ";
                }
                std::cout << std::endl;
            }
            idx++;
        }

        std::cout << std::endl << "=== Test Results ===" << std::endl;
        std::cout << "Total keys tested: " << totalKeys << std::endl;
        std::cout << "Passed keys: " << passedKeys << " (" << (totalKeys ? (100.0 * passedKeys / totalKeys) : 0)
                  << "%)" << std::endl;
        std::cout << "Failed keys: " << failedKeys << " (" << (totalKeys ? (100.0 * failedKeys / totalKeys) : 0)
                  << "%)" << std::endl;
        std::cout << "Total expected values: " << totalExpectedValues << std::endl;
        std::cout << "Total returned values: " << totalReturnedValues << std::endl;
        std::cout << "Missing values: " << missingValues << std::endl;

        if (failedKeys == 0) {
            std::cout << std::endl << "All tests PASSED!" << std::endl;
        } else {
            std::cout << std::endl << "Some tests FAILED!" << std::endl;
        }
    } else {
        std::cout << std::endl << "Verification skipped (--no-verify). Get benchmark complete." << std::endl;
    }
    std::cout << "L0 log buffer size (bytes): " << trlMap.GetL0LogBufferSize() << std::endl;
}

namespace {

// Disjoint key families: inserts use kInsertedKeyTag as first byte, probes use kProbeKeyTag (never inserted).
constexpr uint8_t kInsertedKeyTag = 0xA7;
constexpr uint8_t kProbeKeyTag = 0x5A;

} // namespace

// Insert many keys, then Get() on keys that were never inserted (different first-byte tag); report returned value counts.
void TestTRLMapGetNegativeKeysMultiLevel(const std::vector<axiom::TRLMap::LevelConfig>& levelCfgs,
                                         const std::vector<uint32_t>& weights,
                                         int numInsertions,
                                         int numProbes,
                                         std::optional<uint64_t> seed = std::nullopt) {
    if (levelCfgs.size() != weights.size() || levelCfgs.empty()) {
        std::cerr << "Error: levels and weights must be non-empty and same length" << std::endl;
        return;
    }
    uint64_t wsum = 0;
    for (uint32_t w : weights) wsum += w;
    if (wsum == 0) {
        std::cerr << "Error: sum of weights must be > 0" << std::endl;
        return;
    }
    if (numProbes < 1) {
        std::cerr << "Error: numProbes must be >= 1" << std::endl;
        return;
    }

    std::cout << "=== TRLMap Get Negative-Key Probe (multi-level) ===" << std::endl;
    std::cout << "Levels: " << levelCfgs.size() << std::endl;
    for (size_t i = 0; i < levelCfgs.size(); i++) {
        const auto& c = levelCfgs[i];
        std::cout << "  [" << i << "] bsp=" << static_cast<int>(c.bitSpacePower)
                  << " la=" << static_cast<int>(c.lookaheadBits)
                  << " vb=" << static_cast<int>(c.valueBits)
                  << " range=[" << c.valueMin << "," << c.valueMax << "] weight=" << weights[i] << std::endl;
    }
    std::cout << "Insertions: " << numInsertions << ", probe keys (not inserted): " << numProbes << std::endl;

    std::mt19937 rng;
    if (seed.has_value()) {
        rng.seed(seed.value());
        std::cout << "Using seed: " << seed.value() << std::endl;
    } else {
        std::random_device rd;
        rng.seed(rd());
        std::cout << "Using random seed" << std::endl;
    }

    std::vector<double> wdouble(weights.begin(), weights.end());
    std::discrete_distribution<int> levelDist(wdouble.begin(), wdouble.end());
    std::uniform_int_distribution<int> keyLenDist(24, 40);
    std::uniform_int_distribution<int> valueLenDist(16, 256);
    std::uniform_int_distribution<uint8_t> byteDist(0, 255);

    struct KeyValuePair {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KeyValuePair> pairs(static_cast<size_t>(numInsertions));
    for (int i = 0; i < numInsertions; i++) {
        int keyLen = keyLenDist(rng);
        pairs[i].key.resize(static_cast<size_t>(keyLen));
        pairs[i].key[0] = kInsertedKeyTag;
        for (int j = 1; j < keyLen; j++) {
            pairs[i].key[static_cast<size_t>(j)] = byteDist(rng);
        }
        int valueLen = valueLenDist(rng);
        for (int j = 0; j < valueLen; j++) (void)byteDist(rng);
        int li = levelDist(rng);
        const auto& c = levelCfgs[static_cast<size_t>(li)];
        std::uniform_int_distribution<int> vdist(static_cast<int>(c.valueMin), static_cast<int>(c.valueMax));
        pairs[i].value = static_cast<uint16_t>(vdist(rng));
    }

    long long kb_neg_pregen = -1;
    if (ReadLinuxVmRssKb(&kb_neg_pregen)) {
        std::cout << "[process VmRSS] after pregenerating insert keys/values (no TRLMap yet): " << kb_neg_pregen
                  << " kB (~" << (kb_neg_pregen / 1024.0) << " MiB)" << std::endl;
    } else {
        std::cout << "[process VmRSS] after pregenerating insert keys/values: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after pregenerating insert keys/values (no TRLMap yet)");

    axiom::TRLMap trlMap(levelCfgs);

    int warmupCount = numInsertions / 2;
    for (int i = 0; i < warmupCount; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }
    for (int i = warmupCount; i < numInsertions; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }

    long long kb_neg_after_ins = -1;
    if (ReadLinuxVmRssKb(&kb_neg_after_ins)) {
        std::cout << "[process VmRSS] after all insertions (TRLMap populated): " << kb_neg_after_ins << " kB (~"
                  << (kb_neg_after_ins / 1024.0) << " MiB)" << std::endl;
        if (kb_neg_pregen >= 0) {
            const long long d = kb_neg_after_ins - kb_neg_pregen;
            std::cout << "[process VmRSS] delta (after insertions - after pregen): " << d << " kB (~" << (d / 1024.0)
                      << " MiB) — includes empty TRLMap shell + inserted data vs pregen-only" << std::endl;
        }
    } else {
        std::cout << "[process VmRSS] after all insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after all insertions (TRLMap populated)");

    std::vector<std::vector<uint8_t>> probeKeys(static_cast<size_t>(numProbes));
    for (int i = 0; i < numProbes; i++) {
        int keyLen = keyLenDist(rng);
        probeKeys[static_cast<size_t>(i)].resize(static_cast<size_t>(keyLen));
        probeKeys[static_cast<size_t>(i)][0] = kProbeKeyTag;
        for (int j = 1; j < keyLen; j++) {
            probeKeys[static_cast<size_t>(i)][static_cast<size_t>(j)] = byteDist(rng);
        }
    }

    std::cout << std::endl << "=== Negative-key Get phase ===" << std::endl;
    int64_t totalReturned = 0;
    int probesWithNonEmpty = 0;
    auto t0 = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < numProbes; i++) {
        const auto& k = probeKeys[static_cast<size_t>(i)];
        std::vector<uint16_t> got = trlMap.Get(k.data(), k.size());
        totalReturned += static_cast<int64_t>(got.size());
        if (!got.empty()) probesWithNonEmpty++;
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();

    std::cout << "Probe Gets wall time: " << ns << " ns (" << ns / 1000000.0 << " ms)" << std::endl;
    if (numProbes > 0) {
        std::cout << "Average time per Get: " << (static_cast<double>(ns) / static_cast<double>(numProbes)) << " ns"
                  << std::endl;
    }
    std::cout << std::endl << "=== Negative-key results ===" << std::endl;
    std::cout << "Probe keys: " << numProbes << std::endl;
    std::cout << "Probes with at least one returned value: " << probesWithNonEmpty << " ("
              << (numProbes ? (100.0 * static_cast<double>(probesWithNonEmpty) / static_cast<double>(numProbes)) : 0.0)
              << "%)" << std::endl;
    std::cout << "Total uint16_t values returned (sum of Get result sizes): " << totalReturned << std::endl;
    if (numProbes > 0) {
        std::cout << "Average values returned per probe: "
                  << (static_cast<double>(totalReturned) / static_cast<double>(numProbes)) << std::endl;
    }
}

void TestTRLMapGetNegativeKeys(int bitSpacePower,
                               int numInsertions,
                               int numProbes,
                               uint8_t lookaheadBits,
                               uint16_t maxValue,
                               std::optional<uint64_t> seed = std::nullopt) {
    if (numProbes < 1) {
        std::cerr << "Error: numProbes must be >= 1" << std::endl;
        return;
    }
    std::cout << "=== TRLMap Get Negative-Key Probe (single-level) ===" << std::endl;
    std::cout << "Bit space: 2^" << bitSpacePower << ", lookahead " << static_cast<int>(lookaheadBits)
              << ", max value " << maxValue << std::endl;
    std::cout << "Insertions: " << numInsertions << ", probe keys: " << numProbes << std::endl;

    uint64_t bitSpaceSize = 1ULL << bitSpacePower;
    uint8_t valueBits = 0;
    uint16_t temp = maxValue;
    while (temp > 0) {
        valueBits++;
        temp >>= 1;
    }
    if (valueBits == 0) valueBits = 1;

    std::mt19937 rng;
    if (seed.has_value()) {
        rng.seed(seed.value());
        std::cout << "Using seed: " << seed.value() << std::endl;
    } else {
        std::random_device rd;
        rng.seed(rd());
        std::cout << "Using random seed" << std::endl;
    }

    std::uniform_int_distribution<int> keyLenDist(24, 40);
    std::uniform_int_distribution<int> valueLenDist(16, 256);
    std::uniform_int_distribution<uint8_t> byteDist(0, 255);
    std::uniform_int_distribution<uint16_t> valueDist(1, maxValue);

    struct KeyValuePair {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KeyValuePair> pairs(static_cast<size_t>(numInsertions));
    for (int i = 0; i < numInsertions; i++) {
        int keyLen = keyLenDist(rng);
        pairs[i].key.resize(static_cast<size_t>(keyLen));
        pairs[i].key[0] = kInsertedKeyTag;
        for (int j = 1; j < keyLen; j++) pairs[i].key[static_cast<size_t>(j)] = byteDist(rng);
        int valueLen = valueLenDist(rng);
        for (int j = 0; j < valueLen; j++) (void)byteDist(rng);
        pairs[i].value = valueDist(rng);
    }

    long long kb_neg_sl_pregen = -1;
    if (ReadLinuxVmRssKb(&kb_neg_sl_pregen)) {
        std::cout << "[process VmRSS] after pregenerating insert keys/values (no TRLMap yet): " << kb_neg_sl_pregen
                  << " kB (~" << (kb_neg_sl_pregen / 1024.0) << " MiB)" << std::endl;
    } else {
        std::cout << "[process VmRSS] after pregenerating insert keys/values: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after pregenerating insert keys/values (no TRLMap yet)");

    axiom::TRLMap trlMap(bitSpaceSize, lookaheadBits, valueBits);

    int warmupCount = numInsertions / 2;
    for (int i = 0; i < warmupCount; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }
    for (int i = warmupCount; i < numInsertions; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }

    long long kb_neg_sl_after_ins = -1;
    if (ReadLinuxVmRssKb(&kb_neg_sl_after_ins)) {
        std::cout << "[process VmRSS] after all insertions (TRLMap populated): " << kb_neg_sl_after_ins << " kB (~"
                  << (kb_neg_sl_after_ins / 1024.0) << " MiB)" << std::endl;
        if (kb_neg_sl_pregen >= 0) {
            const long long d = kb_neg_sl_after_ins - kb_neg_sl_pregen;
            std::cout << "[process VmRSS] delta (after insertions - after pregen): " << d << " kB (~" << (d / 1024.0)
                      << " MiB) — includes empty TRLMap shell + inserted data vs pregen-only" << std::endl;
        }
    } else {
        std::cout << "[process VmRSS] after all insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after all insertions (TRLMap populated)");

    std::vector<std::vector<uint8_t>> probeKeys(static_cast<size_t>(numProbes));
    for (int i = 0; i < numProbes; i++) {
        int keyLen = keyLenDist(rng);
        probeKeys[static_cast<size_t>(i)].resize(static_cast<size_t>(keyLen));
        probeKeys[static_cast<size_t>(i)][0] = kProbeKeyTag;
        for (int j = 1; j < keyLen; j++) probeKeys[static_cast<size_t>(i)][static_cast<size_t>(j)] = byteDist(rng);
    }

    std::cout << std::endl << "=== Negative-key Get phase ===" << std::endl;
    int64_t totalReturned = 0;
    int probesWithNonEmpty = 0;
    auto t0 = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < numProbes; i++) {
        const auto& k = probeKeys[static_cast<size_t>(i)];
        std::vector<uint16_t> got = trlMap.Get(k.data(), k.size());
        totalReturned += static_cast<int64_t>(got.size());
        if (!got.empty()) probesWithNonEmpty++;
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();

    std::cout << "Probe Gets wall time: " << ns << " ns (" << ns / 1000000.0 << " ms)" << std::endl;
    if (numProbes > 0) {
        std::cout << "Average time per Get: " << (static_cast<double>(ns) / static_cast<double>(numProbes)) << " ns"
                  << std::endl;
    }
    std::cout << std::endl << "=== Negative-key results ===" << std::endl;
    std::cout << "Probe keys: " << numProbes << std::endl;
    std::cout << "Probes with at least one returned value: " << probesWithNonEmpty << " ("
              << (numProbes ? (100.0 * static_cast<double>(probesWithNonEmpty) / static_cast<double>(numProbes)) : 0.0)
              << "%)" << std::endl;
    std::cout << "Total uint16_t values returned (sum of Get result sizes): " << totalReturned << std::endl;
    if (numProbes > 0) {
        std::cout << "Average values returned per probe: "
                  << (static_cast<double>(totalReturned) / static_cast<double>(numProbes)) << std::endl;
    }
}

void TestInsertion(int numThreads, int kvPairsPerThread, size_t walMaxBytes = 64 * 1024, size_t walMaxEntries = 1000, std::optional<uint64_t> seed = std::nullopt, size_t numKeysToDump = 0) {
    std::cout << "=== Database Insertion Test ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Key-value pairs per thread: " << kvPairsPerThread << std::endl;
    std::cout << "Total key-value pairs: " << (numThreads * kvPairsPerThread) << std::endl;
    std::cout << "WAL max bytes: " << walMaxBytes << " (" << (walMaxBytes / 1024.0) << " KB)" << std::endl;
    std::cout << "WAL max entries: " << walMaxEntries << std::endl;
    
    // Configure database
    axiom::DatabaseConfig config;
    config.data_directory = "./test_data";
    config.num_memtables = 4;
    // config.num_memtables = 8;
    // config.num_memtables = 16;
    config.max_memtable_size = 64 * 1024 * 1024; // 64 MiB
    // config.max_memtable_size = 128 * 1024 * 1024; // 64 MiB
    // config.max_memtable_size = 256 * 1024 * 1024; // 64 MiB
    config.pages_before_flush = 16; // Must be power of 2, divisible by 8
    config.num_flush_threads = 1;
    config.wal_max_bytes_threshold = walMaxBytes;
    config.wal_max_entries_threshold = walMaxEntries;
    
    // Create database instance
    axiom::Database db(config);
    
    // Pre-generate thread seeds for randomness
    std::vector<uint64_t> threadSeeds(numThreads);
    if (seed.has_value()) {
        // Each thread gets base_seed + threadID
        uint64_t baseSeed = seed.value();
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = baseSeed + i;
        }
        std::cout << "Using base seed: " << baseSeed << " (threads get seeds " << baseSeed << " to " << (baseSeed + numThreads - 1) << ")" << std::endl;
    } else {
        std::random_device rd;
        std::mt19937 masterRNG(rd());
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = masterRNG();
        }
        std::cout << "Using random seeds" << std::endl;
    }
    
    // Record start time
    auto start = std::chrono::high_resolution_clock::now();
    
    // Track per-thread statistics
    std::vector<std::chrono::nanoseconds> threadTimes(numThreads);
    std::vector<int> threadErrors(numThreads, 0);
    std::mutex statsMutex;
    
    // Launch threads
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            // Create RNG for this thread
            std::mt19937 rng(threadSeeds[threadID]);
            std::uniform_int_distribution<int> keyLenDist(8, 64);
            std::uniform_int_distribution<int> valueLenDist(16, 256);
            std::uniform_int_distribution<uint8_t> byteDist(0, 255);
            
            // Record thread start time
            auto threadStart = std::chrono::high_resolution_clock::now();
            
            int errorCount = 0;
            
            // Insert key-value pairs
            for (int i = 0; i < kvPairsPerThread; i++) {
                // Generate random key
                int keyLen = keyLenDist(rng);
                std::vector<uint8_t> key(keyLen);
                for (int j = 0; j < keyLen; j++) {
                    key[j] = byteDist(rng);
                }
                
                // Dump key if requested (only from thread 0)
                if (threadID == 0 && static_cast<size_t>(i) < numKeysToDump) {
                    std::ostringstream oss;
                    oss << std::hex << std::setfill('0');
                    for (size_t j = 0; j < key.size(); j++) {
                        oss << std::setw(2) << static_cast<unsigned int>(key[j]);
                    }
                    std::cout << oss.str() << std::endl;
                }
                
                // Generate random value
                int valueLen = valueLenDist(rng);
                std::vector<uint8_t> value(valueLen);
                for (int j = 0; j < valueLen; j++) {
                    value[j] = byteDist(rng);
                }
                
                // Insert into database
                std::error_code error = db.Put(key.data(), key.size(), value.data(), value.size());
                if (error) {
                    errorCount++;
                }
            }
            
            // Record thread elapsed time
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            
            std::lock_guard<std::mutex> lock(statsMutex);
            threadTimes[threadID] = threadElapsed;
            threadErrors[threadID] = errorCount;
        });
    }
    
    // Wait for all threads to complete
    for (auto& t : threads) {
        t.join();
    }
    
    // Record end time
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    
    // Calculate statistics
    std::chrono::nanoseconds totalThreadTime(0);
    int totalErrors = 0;
    for (size_t i = 0; i < threadTimes.size(); i++) {
        totalThreadTime += threadTimes[i];
        totalErrors += threadErrors[i];
    }
    
    int totalPairs = numThreads * kvPairsPerThread;
    auto avgThreadTime = totalThreadTime / numThreads;
    auto avgPerThreadInsertion = avgThreadTime.count() / static_cast<double>(kvPairsPerThread);
    auto avgWallClockInsertion = elapsed.count() / static_cast<double>(totalPairs);
    
    // Print results
    std::cout << "Inserted " << totalPairs << " key-value pairs using " << numThreads << " threads in " 
              << elapsed.count() << " ns (" 
              << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (per thread): " << avgPerThreadInsertion << " ns ("
              << avgPerThreadInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (wall-clock): " << avgWallClockInsertion << " ns ("
              << avgWallClockInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total errors: " << totalErrors << " out of " << totalPairs << " insertions" << std::endl;
    
    // Force flush all memtables to SSTables before shutdown
    std::cout << "Forcing flush of all memtables to SSTables..." << std::endl;
    db.ForceFlush();
    std::cout << "Flush complete." << std::endl;
    
    // Print bucket metadata summary stats
    db.PrintBucketStats();
    
    // Shutdown database gracefully
    db.Shutdown();
}

void TestGet(int numThreads, int getsPerThread, std::optional<uint64_t> seed = std::nullopt, size_t numKeysToDump = 0) {
    std::cout << "=== Database Get Test ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Get operations per thread: " << getsPerThread << std::endl;
    std::cout << "Total Get operations: " << (numThreads * getsPerThread) << std::endl;
    
    // Configure database (same as insertion test)
    axiom::DatabaseConfig config;
    config.data_directory = "./test_data";
    config.num_memtables = 4;
    config.max_memtable_size = 64 * 1024 * 1024; // 64 MiB
    config.pages_before_flush = 16;
    config.num_flush_threads = 1;
    
    // Create database instance (will load existing data)
    axiom::Database db(config);
    
    // Pre-generate thread seeds for randomness (same as insertion test)
    std::vector<uint64_t> threadSeeds(numThreads);
    if (seed.has_value()) {
        // Each thread gets base_seed + threadID
        uint64_t baseSeed = seed.value();
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = baseSeed + i;
        }
        std::cout << "Using base seed: " << baseSeed << " (threads get seeds " << baseSeed << " to " << (baseSeed + numThreads - 1) << ")" << std::endl;
    } else {
        std::random_device rd;
        std::mt19937 masterRNG(rd());
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = masterRNG();
        }
        std::cout << "Using random seeds" << std::endl;
    }
    
    // Record start time
    auto start = std::chrono::high_resolution_clock::now();
    
    // Track per-thread statistics
    std::vector<std::chrono::nanoseconds> threadTimes(numThreads);
    std::vector<int> threadFound(numThreads, 0);
    std::vector<int> threadNotFound(numThreads, 0);
    std::vector<int> threadErrors(numThreads, 0);
    std::mutex statsMutex;
    
    // Launch threads
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            // Create RNG for this thread (same distribution as insertion test)
            std::mt19937 rng(threadSeeds[threadID]);
            std::uniform_int_distribution<int> keyLenDist(8, 64);
            std::uniform_int_distribution<int> valueLenDist(16, 256);
            std::uniform_int_distribution<uint8_t> byteDist(0, 255);
            
            // Record thread start time
            auto threadStart = std::chrono::high_resolution_clock::now();
            
            int foundCount = 0;
            int notFoundCount = 0;
            int errorCount = 0;
            
            // Perform Get operations
            for (int i = 0; i < getsPerThread; i++) {
                // Generate random key (same distribution as insertion test)
                int keyLen = keyLenDist(rng);
                std::vector<uint8_t> key(keyLen);
                for (int j = 0; j < keyLen; j++) {
                    key[j] = byteDist(rng);
                }
                
                // Dump key if requested (only from thread 0)
                if (threadID == 0 && static_cast<size_t>(i) < numKeysToDump) {
                    std::ostringstream oss;
                    oss << std::hex << std::setfill('0');
                    for (size_t j = 0; j < key.size(); j++) {
                        oss << std::setw(2) << static_cast<unsigned int>(key[j]);
                    }
                    std::cout << oss.str() << std::endl;
                }
                
                // Generate random value to keep RNG state in sync with insertion test
                // (even though we don't use it for Get operations)
                int valueLen = valueLenDist(rng);
                std::vector<uint8_t> value(valueLen);
                for (int j = 0; j < valueLen; j++) {
                    value[j] = byteDist(rng);
                }
                
                // Perform Get operation
                std::vector<uint8_t> value_out;
                std::error_code error;
                bool found = db.Get(key.data(), key.size(), value_out, error);
                
                if (error) {
                    errorCount++;
                } else if (found) {
                    foundCount++;
                } else {
                    notFoundCount++;
                    // Print the key that wasn't found
                    std::ostringstream oss;
                    oss << std::hex << std::setfill('0');
                    for (size_t j = 0; j < key.size(); j++) {
                        oss << std::setw(2) << static_cast<unsigned int>(key[j]);
                    }
                    std::cout << "Key not found: " << oss.str() << std::endl;
                }
            }
            
            // Record thread elapsed time
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            
            std::lock_guard<std::mutex> lock(statsMutex);
            threadTimes[threadID] = threadElapsed;
            threadFound[threadID] = foundCount;
            threadNotFound[threadID] = notFoundCount;
            threadErrors[threadID] = errorCount;
        });
    }
    
    // Wait for all threads to complete
    for (auto& t : threads) {
        t.join();
    }
    
    // Record end time
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    
    // Calculate statistics
    std::chrono::nanoseconds totalThreadTime(0);
    int totalFound = 0;
    int totalNotFound = 0;
    int totalErrors = 0;
    for (size_t i = 0; i < threadTimes.size(); i++) {
        totalThreadTime += threadTimes[i];
        totalFound += threadFound[i];
        totalNotFound += threadNotFound[i];
        totalErrors += threadErrors[i];
    }
    
    int totalGets = numThreads * getsPerThread;
    auto avgThreadTime = totalThreadTime / numThreads;
    auto avgPerThreadGet = avgThreadTime.count() / static_cast<double>(getsPerThread);
    auto avgWallClockGet = elapsed.count() / static_cast<double>(totalGets);
    
    // Print results
    std::cout << "Performed " << totalGets << " Get operations using " << numThreads << " threads in " 
              << elapsed.count() << " ns (" 
              << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per Get (per thread): " << avgPerThreadGet << " ns ("
              << avgPerThreadGet / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per Get (wall-clock): " << avgWallClockGet << " ns ("
              << avgWallClockGet / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Keys successfully found: " << totalFound << " (" 
              << (100.0 * totalFound / totalGets) << "%)" << std::endl;
    std::cout << "Keys not found: " << totalNotFound << " (" 
              << (100.0 * totalNotFound / totalGets) << "%)" << std::endl;
    std::cout << "Errors: " << totalErrors << " (" 
              << (100.0 * totalErrors / totalGets) << "%)" << std::endl;
    
    // Shutdown database gracefully
    db.Shutdown();
}

void DumpKeys(const std::string& bucket_id, size_t num_to_dump, const std::string& data_directory) {
    std::cout << "=== Dumping Keys from Bucket ===" << std::endl;
    std::cout << "Bucket ID: " << bucket_id << std::endl;
    std::cout << "Number of keys to dump: " << num_to_dump << std::endl;
    std::cout << "Data directory: " << data_directory << std::endl;
    std::cout << std::endl;
    
    // Load bucket metadata
    axiom::BucketMetadata metadata;
    std::error_code error = metadata.load_from_disk(data_directory, bucket_id);
    if (error) {
        std::cerr << "Error loading bucket metadata: " << error.message() << std::endl;
        return;
    }
    
    size_t keys_dumped = 0;
    size_t total_pages = metadata.num_pages();
    
    // Allocate aligned buffer for O_DIRECT (reused across pages)
    void* aligned_buffer_raw = nullptr;
    if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
        std::cerr << "Error: Failed to allocate aligned buffer" << std::endl;
        return;
    }
    uint8_t* page_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
    
    // Helper function to read a page (can read both base and overflow pages)
    auto read_page = [&](size_t page_idx, ssize_t* bytes_read_out) -> bool {
        if (page_idx >= total_pages) {
            return false;
        }
        
        std::string sstable_path = metadata.get_sstable_path(page_idx, data_directory);
        size_t page_offset_in_sstable = metadata.get_page_offset_in_sstable(page_idx);
        
        int fd = axiom::storage::open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
        if (fd < 0) {
            return false;
        }
        
        off_t seek_offset = static_cast<off_t>(page_offset_in_sstable * 4096);
        if (axiom::storage::lseek(fd, seek_offset, SEEK_SET) < 0) {
            axiom::storage::close(fd);
            return false;
        }
        
        ssize_t bytes_read = axiom::storage::read(fd, page_buffer, 4096);
        axiom::storage::close(fd);
        
        if (bytes_read < 0) {
            return false;
        }
        
        *bytes_read_out = bytes_read;
        return true;
    };
    
    // Iterate through all pages sequentially (base and overflow)
    size_t current_page = 0;
    size_t pos = 0;
    ssize_t current_bytes_read = 0;
    bool page_loaded = false;
    
    while (current_page < total_pages && keys_dumped < num_to_dump) {
        // Load current page if not loaded
        if (!page_loaded) {
            // Find next base page to start from
            while (current_page < total_pages && !metadata.is_page_valid(current_page)) {
                current_page++;
            }
            if (current_page >= total_pages) {
                break;
            }
            
            if (!read_page(current_page, &current_bytes_read)) {
                current_page++;
                continue;
            }
            
            if (current_bytes_read < 2) {
                current_page++;
                continue;
            }
            
            // Skip first 2 bytes (header) on base pages
            pos = 2;
            page_loaded = true;
        }
        
        // Extract keys from current position
        while (pos < static_cast<size_t>(current_bytes_read) && keys_dumped < num_to_dump) {
            // Decode key length varint (may span pages)
            uint32_t key_len = 0;
            size_t key_len_bytes = 0;
            bool key_len_complete = false;
            size_t key_varint_pos = pos;
            
            while (!key_len_complete && key_len_bytes < axiom::VARINT_MAX_BYTES) {
                if (key_varint_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // // Skip first 2 bytes if base page, otherwise start at 0
                    // key_varint_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                    key_varint_pos = 2;
                }
                
                key_len = key_len << 7 | (page_buffer[key_varint_pos] & 0x7F);
                if (!(page_buffer[key_varint_pos] & 0x80)) {
                    key_len_complete = true;
                }
                key_len_bytes++;
                key_varint_pos++;
            }
            
            if (!key_len_complete) {
                break;  // Invalid varint, move to next page
            }
            
            pos = key_varint_pos;
            
            // Read key bytes (may span pages)
            std::vector<uint8_t> key;
            key.reserve(key_len);
            size_t key_bytes_read = 0;
            size_t key_pos = pos;
            
            while (key_bytes_read < key_len) {
                if (key_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // Skip first 2 bytes if base page, otherwise start at 0
                    key_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                }
                
                size_t bytes_to_read = std::min(static_cast<size_t>(key_len - key_bytes_read), 
                                                static_cast<size_t>(current_bytes_read - key_pos));
                key.insert(key.end(), page_buffer + key_pos, page_buffer + key_pos + bytes_to_read);
                key_bytes_read += bytes_to_read;
                key_pos += bytes_to_read;
            }
            
            pos = key_pos;
            
            // Print key in hex format
            std::ostringstream oss;
            oss << std::hex << std::setfill('0');
            for (size_t i = 0; i < key.size(); i++) {
                oss << std::setw(2) << static_cast<unsigned int>(key[i]);
            }
            std::cout << oss.str() << std::endl;
            keys_dumped++;
            
            // Decode value length varint (may span pages)
            uint32_t value_len = 0;
            size_t value_len_bytes = 0;
            bool value_len_complete = false;
            size_t value_varint_pos = pos;
            
            while (!value_len_complete && value_len_bytes < axiom::VARINT_MAX_BYTES) {
                if (value_varint_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // Skip first 2 bytes if base page, otherwise start at 0
                    value_varint_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                }
                
                value_len = value_len << 7 | (page_buffer[value_varint_pos] & 0x7F);
                if (!(page_buffer[value_varint_pos] & 0x80)) {
                    value_len_complete = true;
                }
                value_len_bytes++;
                value_varint_pos++;
            }
            
            if (!value_len_complete) {
                break;  // Invalid varint, move to next page
            }
            
            pos = value_varint_pos;
            
            // Skip value bytes (may span pages)
            size_t value_bytes_skipped = 0;
            size_t value_pos = pos;
            
            while (value_bytes_skipped < value_len) {
                if (value_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // Skip first 2 bytes if base page, otherwise start at 0
                    value_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                }
                
                size_t bytes_to_skip = std::min(static_cast<size_t>(value_len - value_bytes_skipped),
                                                static_cast<size_t>(current_bytes_read - value_pos));
                value_bytes_skipped += bytes_to_skip;
                value_pos += bytes_to_skip;
            }
            
            // Update position for next key (starts immediately after value)
            pos = value_pos;
            page_loaded = true;  // Page is still loaded
        }
        
        // Move to next base page
        current_page++;
        page_loaded = false;
    }
    
done:
    free(aligned_buffer_raw);
    
    std::cout << std::endl;
    std::cout << "Dumped " << keys_dumped << " keys" << std::endl;
}

void DumpPrefixInfo(const std::string& bucket_id, const std::string& data_directory) {
    // Load bucket metadata
    axiom::BucketMetadata metadata;
    std::error_code error = metadata.load_from_disk(data_directory, bucket_id);
    if (error) {
        std::cerr << "Error loading bucket metadata: " << error.message() << std::endl;
        return;
    }
    
    size_t total_pages = metadata.num_pages();
    
    // Iterate through all pages and dump prefix info
    for (size_t page_index = 0; page_index < total_pages; page_index++) {
        // Get prefix bytes
        std::vector<uint8_t> prefix = metadata.get_prefix(page_index);
        
        // Get diff_depth
        uint32_t diff_depth = metadata.get_diff_depth(page_index);
        
        // Get differentiator
        uint8_t differentiator = metadata.get_differentiator(page_index);
        
        // Output: page_index: <prefix_hex> diff_depth=<number> differentiator=<hex>
        std::cout << page_index << ": ";
        
        // Print prefix bytes in hex
        std::ostringstream prefix_oss;
        prefix_oss << std::hex << std::setfill('0');
        for (size_t i = 0; i < prefix.size(); i++) {
            prefix_oss << std::setw(2) << static_cast<unsigned int>(prefix[i]);
        }
        std::cout << prefix_oss.str();
        
        // Print diff_depth as decimal number
        std::cout << " diff_depth=" << std::dec << diff_depth;
        
        // Print differentiator in hex
        std::cout << " differentiator=" << std::hex << std::setfill('0') << std::setw(2) 
                  << static_cast<unsigned int>(differentiator) << std::dec;
        
        std::cout << std::endl;
    }
}

// Missing-key forensics: sweeps record (index, key bytes); the invariant
// disk scan then reports per-key on-disk presence, separating write-path
// loss (absent from disk) from routing loss (present but unroutable).
static std::mutex g_missing_keys_mu;
static std::vector<std::pair<size_t, std::string>> g_missing_keys;

// CHUNK SIZE, the fence-resolution lever. Measured: a Get resolves ONE candidate
// (calls/get=1.00), the chunk it lands in spans ~1023 pages (span/call=1023.3), and the
// separator walk is LINEAR over that span, averaging 512 DecodeVarint+memcmp per Get
// (seps/call=511.5). The one-entry chunk cache hits 0.2% -- exactly 1/469 chunks, i.e.
// chance -- so essentially EVERY Get also pays a full zstd decompress of the chunk's
// separator stream. Together ~23% of at-rest reader CPU.
// Both costs are PROPORTIONAL TO CHUNK SIZE: a smaller chunk decompresses less and is
// walked less. Shrinking it multiplies only the per-chunk overhead (one ChunkEntry and one
// inter-chunk separator each), and the top-level search over chunk_separators grows as
// log2(nchunks) -- 469 -> 7500 chunks is 9 -> 13 compares.
// Env-overridable so ONE binary serves every arm of the sweep and no compile lands
// mid-measurement. Default 1024 = the shipped value, so unset is byte-identical.
// NOTE this changes on-disk chunk granularity, so every arm must build its own data.
static size_t AxiomChunkPages() {
    static const size_t v = [] {
        if (const char* e = std::getenv("AXIOM_CHUNK_PAGES")) {
            const long n = std::atol(e);
            if (n > 0) return static_cast<size_t>(n);
        }
        return static_cast<size_t>(1024);
    }();
    return v;
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        PrintUsage(argv[0]);
        return 1;
    }
    
    std::string mode = argv[1];
    
    // Handle --print-sizes
    if (mode == "--print-sizes") {
        // Create a temporary TRLMap to access Chunk size
        axiom::TRLMap tempMap(1024, 8, 16);  // Default: 8 lookahead bits, 16 value bits
        // Use offsetof or create a test chunk
        struct TestChunk {
            uint8_t* data;
            uint32_t size;
            uint32_t capacity;
        };
        std::cout << "sizeof(uint8_t*): " << sizeof(uint8_t*) << " bytes" << std::endl;
        std::cout << "sizeof(uint32_t): " << sizeof(uint32_t) << " bytes" << std::endl;
        std::cout << "sizeof(std::atomic<uint8_t>): " << sizeof(std::atomic<uint8_t>) << " bytes" << std::endl;
        std::cout << "sizeof(TestChunk): " << sizeof(TestChunk) << " bytes" << std::endl;
        std::cout << "Expected Chunk size: " << (sizeof(uint8_t*) + sizeof(uint32_t) + sizeof(uint32_t)) << " bytes" << std::endl;
        return 0;
    }

    if (mode == "--estimate-trl-multi-bits") {
        if (argc < 4) {
            std::cerr << "Usage: " << argv[0] << " --estimate-trl-multi-bits <levels.json> <total_elements>" << std::endl;
            return 1;
        }
        const uint64_t n = std::strtoull(argv[3], nullptr, 10);
        try {
            const uint64_t bits =
                axiom::TRLMap::EstimateMultiLevelTotalBitsFromLevelsJson(argv[2], n);
            const long double bytes = static_cast<long double>(bits) / 8.0L;
            const long double gib = bytes / (1024.0L * 1024.0L * 1024.0L);
            const axiom::TRLMap::MultiLevelChunkLoadEstimate chunk_est =
                axiom::TRLMap::EstimateMultiLevelChunkLoadFromLevelsJson(argv[2], n);
            std::cout << "total_elements: " << n << std::endl;
            std::cout << "estimated total bits (model): " << bits << std::endl;
            std::cout << "if interpreted as bytes (bits/8): " << std::fixed << std::setprecision(2)
                      << static_cast<double>(bytes) << " (" << static_cast<double>(gib) << " GiB)"
                      << std::endl;
            std::cout << "chunk fullness (uniform hash into slot space; slots_per_chunk="
                      << axiom::kTrlSlotsPerChunk << "):" << std::endl;
            for (size_t i = 0; i < chunk_est.per_level.size(); ++i) {
                const axiom::TRLMap::LevelChunkLoadEstimate& pl = chunk_est.per_level[i];
                std::cout << "  level " << i << ": slots=2^bsp=" << pl.num_slots
                          << " chunks=" << pl.num_chunks << " elements=" << pl.num_elements
                          << " avg_entries_per_chunk=" << std::setprecision(6) << pl.avg_elements_per_chunk
                          << std::endl;
            }
            std::cout << "  all levels: total_chunks=" << chunk_est.total_chunks
                      << " total_elements=" << chunk_est.total_elements
                      << " global_avg_entries_per_chunk=" << std::setprecision(6)
                      << chunk_est.global_avg_elements_per_chunk << std::endl;
            std::cout << std::defaultfloat;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 1;
        }
        return 0;
    }
    
    // Handle --test-shift-bits
    if (mode == "--test-shift-bits") {
        RunShiftBitsTests();
        return 0;
    }
    if (mode == "--test-absl-btree-mem") {
        return RunAbseilBtreeMemTest(argc - 2, argv + 2);
    }
    // Unit test for TRLMap::RelabelLevelValue -- the in-place bottom generation flip.
    // This is pure mapping logic (which id a level's entries decode to), and mapping bugs
    // here are SILENT: routes keep resolving, just to the wrong run. So it is tested
    // standalone before being wired into the merge commit.
    if (mode == "--test-trlmap-relabel") {
        using axiom::TRLMap;
        auto fail = [](const std::string& why) {
            std::cerr << "[relabel] FAIL: " << why << std::endl;
            return 1;
        };
        // Two graded levels plus the two single-value bottom halves, mirroring
        // database.cpp's construction (valueBits 0, valueMin == valueMax).
        std::vector<TRLMap::LevelConfig> cfgs;
        {
            TRLMap::LevelConfig g;  g.bitSpacePower = 16; g.lookaheadBits = 8;
            g.valueBits = 4; g.valueMin = 0; g.valueMax = 7;
            cfgs.push_back(g);
        }
        for (uint16_t half = 0; half < 2; ++half) {
            TRLMap::LevelConfig b;  b.bitSpacePower = 16; b.lookaheadBits = 8;
            b.valueBits = 0; b.valueMin = static_cast<uint16_t>(100 + half);
            b.valueMax = b.valueMin;
            cfgs.push_back(b);
        }
        TRLMap map(cfgs, 1, "", false);
        const uint32_t kBottomA = 1, kBottomB = 2;
        const uint16_t kIdA = 100, kIdB = 101;

        // Populate bottom half A under id 100.
        constexpr size_t kN = 20000;
        std::vector<uint64_t> hashes(kN);
        std::mt19937_64 rng(12345);
        for (size_t i = 0; i < kN; ++i) hashes[i] = rng();
        std::vector<uint64_t> scratch = hashes;
        map.PutHashBatch(scratch.data(), scratch.size(), kIdA);

        auto count_under = [&](uint16_t want) {
            size_t hit = 0;
            for (uint64_t h : hashes) {
                for (uint16_t v : map.GetByHash(h)) if (v == want) { ++hit; break; }
            }
            return hit;
        };
        const size_t before = count_under(kIdA);
        if (before != kN)
            return fail("pre-relabel: only " + std::to_string(before) + "/" +
                        std::to_string(kN) + " keys resolve to id 100");

        // SWAPPING TWO ADJACENT IDS IS NEVER REPRESENTABLE. Level value ranges must ascend
        // with level index, and exchanging an adjacent ascending pair always yields a
        // descending one. This is not an occasional block -- it is total, and it is why a
        // two-id ping-pong cannot express an in-place generation flip at all. (Learned the
        // expensive way: without this guard the swap succeeded here and the first
        // end-to-end run aborted in the next governor rebuild with "value ranges must be
        // non-overlapping and increasing".)
        if (!map.CanRelabelLevelValue(kBottomA, kIdB))
            return fail("adjacent-id swap reported unrepresentable");
        if (!map.RelabelLevelValue(kBottomA, kIdB))
            return fail("RelabelLevelValue(bottomA -> 101) refused");
        // Post-swap the ids are DESCENDING by level index, which is legal: only
        // non-overlap is required. Every key must now decode to 101 and none to 100.
        if (count_under(kIdB) != kN)
            return fail("post-swap: only " + std::to_string(count_under(kIdB)) + "/" +
                        std::to_string(kN) + " keys resolve to 101");
        if (count_under(kIdA) != 0)
            return fail("post-swap: keys still resolve to the retired id 100");
        {
            const auto l = map.GetLevelLayout();
            if (l[kBottomA].cfg.valueMin != kIdB || l[kBottomB].cfg.valueMin != kIdA)
                return fail("ids not swapped");
        }
        if (!map.RelabelLevelValue(kBottomA, kIdA)) return fail("swap back refused");
        if (count_under(kIdA) != kN) return fail("round trip lost keys");

        // WHAT DOES WORK: the LAST level taking a higher, unowned id -- no upper neighbour
        // to violate. This is the shape a monotonically ascending bottom id block gives us,
        // as opposed to alternating between two fixed ids.
        const uint16_t kIdNext = 200;
        if (!map.CanRelabelLevelValue(kBottomB, kIdNext))
            return fail("last level -> higher free id reported unrepresentable");
        // Move the population into the last level first so the retarget is meaningful.
        if (!map.RelabelLevelValue(kBottomB, kIdNext))
            return fail("RelabelLevelValue(bottomB -> 200) refused");
        if (map.GetLevelLayout()[kBottomB].cfg.valueMin != kIdNext)
            return fail("last level did not take the new id");
        // Restore for the remaining assertions.
        if (!map.RelabelLevelValue(kBottomB, kIdB)) return fail("restore refused");

        // A refused relabel must change NOTHING: the population still resolves to 100 and
        // nothing leaked to 101. A partially-applied refusal would be the worst outcome --
        // the merge decides whether to skip inserts based on the predicate, so a refusal
        // that half-applied would lose routes with no invariant to catch it.
        if (count_under(kIdA) != kN)
            return fail("refused relabel disturbed the population: " +
                        std::to_string(count_under(kIdA)) + "/" + std::to_string(kN));
        if (count_under(kIdB) != 0)
            return fail("refused relabel leaked keys to the sibling id");

        const auto lls = map.GetLevelLayout();
        if (lls.size() != cfgs.size()) return fail("level count changed");
        if (lls[kBottomA].cfg.valueMin != kIdA || lls[kBottomB].cfg.valueMin != kIdB)
            return fail("ids moved despite refusal: A=" +
                        std::to_string(lls[kBottomA].cfg.valueMin) + " B=" +
                        std::to_string(lls[kBottomB].cfg.valueMin));
        if (lls[kBottomA].cfg.bitSpacePower != 16 || lls[kBottomA].cfg.lookaheadBits != 8)
            return fail("geometry changed");
        if (map.GetLevelPackedEntryCount(kBottomA) != kN)
            return fail("entry count moved: " +
                        std::to_string(map.GetLevelPackedEntryCount(kBottomA)));
        if (map.GetLevelPackedEntryCount(kBottomB) != 0)
            return fail("sibling gained entries");

        // REFUSALS. A multi-value level must never be relabeled -- its id is packed into
        // every entry, so a config swap would mis-decode the whole level.
        if (map.RelabelLevelValue(0, kIdB))
            return fail("relabeled a valueBits>0 level (must refuse)");
        // Refuse when the target id belongs to a POPULATED sibling.
        std::vector<uint64_t> s2(1024);
        for (size_t i = 0; i < s2.size(); ++i) s2[i] = rng();
        map.PutHashBatch(s2.data(), s2.size(), kIdB);
        if (map.RelabelLevelValue(kBottomA, kIdB))
            return fail("relabeled into a populated sibling (must refuse)");

        std::cout << "[relabel] PASS: adjacent-id swap works (non-overlap only), "
                  << "last-level -> higher free id works, state untouched on refusal" << std::endl;
        return 0;
    }
    // Handle --test-trlmap-serialize
    if (mode == "--test-trlmap-serialize") {
        std::optional<uint64_t> seed = std::nullopt;
        std::optional<int> bit_space_power = std::nullopt;
        std::optional<size_t> num_elements = std::nullopt;
        std::optional<int> lookahead_bits = std::nullopt;
        std::optional<int> value_bits = std::nullopt;
        bool nocleanup = false;
        int positional = 0;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            if (arg == "--nocleanup") {
                nocleanup = true;
                continue;
            }
            try {
                switch (positional) {
                    case 0: seed = static_cast<uint64_t>(std::stoull(arg)); break;
                    case 1: bit_space_power = std::stoi(arg); break;
                    case 2: num_elements = static_cast<size_t>(std::stoull(arg)); break;
                    case 3: lookahead_bits = std::stoi(arg); break;
                    case 4: value_bits = std::stoi(arg); break;
                    default:
                        std::cerr << "Too many positional arguments" << std::endl;
                        return 1;
                }
            } catch (...) {
                std::cerr << "Invalid argument: " << arg << std::endl;
                return 1;
            }
            positional++;
        }
        axiom::RunTRLMapSerializeTests(seed);
        axiom::RunTRLMapSerializeTwoChunkTests(seed);
        axiom::RunTRLMapReplayTests(seed, bit_space_power, num_elements, lookahead_bits, nocleanup);
        return 0;
    }

    // Handle --test-trlmap-continuation-stats
    // Positional args (like other TRLMap tests):
    //   0: seed (optional)
    //   1: bit_space_power
    //   2: num_elements
    //   3: lookahead_bits
    //   4: value_bits
    if (mode == "--test-trlmap-continuation-stats") {
        std::optional<uint64_t> seed = std::nullopt;
        std::optional<int> bit_space_power = std::nullopt;
        std::optional<size_t> num_elements = std::nullopt;
        std::optional<int> lookahead_bits = std::nullopt;
        std::optional<int> value_bits = std::nullopt;

        int positional = 0;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            try {
                switch (positional) {
                    case 0: seed = static_cast<uint64_t>(std::stoull(arg)); break;
                    case 1: bit_space_power = std::stoi(arg); break;
                    case 2: num_elements = static_cast<size_t>(std::stoull(arg)); break;
                    case 3: lookahead_bits = std::stoi(arg); break;
                    case 4: value_bits = std::stoi(arg); break;
                    default:
                        std::cerr << "Too many positional arguments" << std::endl;
                        return 1;
                }
            } catch (...) {
                std::cerr << "Invalid argument: " << arg << std::endl;
                return 1;
            }
            positional++;
        }

        axiom::RunTRLMapContinuationStatsTests(seed, bit_space_power, num_elements, lookahead_bits, value_bits);
        return 0;
    }
    // Handle --test-trlmap
    if (mode == "--test-trlmap") {
        int numThreads = 1;
        int numElements = 1 << 28;  // 2^28 = 268435456
        std::optional<std::string> levelsJsonPath;
        std::optional<uint64_t> seed;
        double levelLoadFillRatio = 0.0;
        int levelLoadPollMs = 1000;
        bool streamKeys = false;
        int64_t fpProbes = 0;
        bool replenishTest = false;
        bool crossCompactTest = false;
        std::vector<int> positionals;

        for (int i = 2; i < argc;) {
            std::string arg = argv[i];
            if (arg == "--levels-json" || arg == "--level-json") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --levels-json requires a path" << std::endl;
                    return 1;
                }
                levelsJsonPath = std::string(argv[i + 1]);
                i += 2;
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --seed requires a value" << std::endl;
                    return 1;
                }
                seed = static_cast<uint64_t>(std::strtoull(argv[i + 1], nullptr, 10));
                i += 2;
            } else if (arg == "--level-load-fill-ratio") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --level-load-fill-ratio requires a value" << std::endl;
                    return 1;
                }
                levelLoadFillRatio = std::atof(argv[i + 1]);
                i += 2;
            } else if (arg == "--level-load-poll-ms") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --level-load-poll-ms requires a value" << std::endl;
                    return 1;
                }
                levelLoadPollMs = std::atoi(argv[i + 1]);
                if (levelLoadPollMs < 1) {
                    std::cerr << "Error: --level-load-poll-ms must be >= 1" << std::endl;
                    return 1;
                }
                i += 2;
            } else if (arg == "--stream-keys") {
                streamKeys = true;
                ++i;
            } else if (arg == "--replenish-test") {
                replenishTest = true;
                ++i;
            } else if (arg == "--cross-compact-test") {
                crossCompactTest = true;
                ++i;
            } else if (arg == "--fp-probes") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --fp-probes requires a count" << std::endl;
                    return 1;
                }
                fpProbes = std::atoll(argv[i + 1]);
                i += 2;
            } else if (!arg.empty() && arg[0] != '-') {
                positionals.push_back(std::atoi(arg.c_str()));
                ++i;
            } else {
                std::cerr << "Error: unknown flag for --test-trlmap: " << arg << std::endl;
                return 1;
            }
        }

        if (!positionals.empty()) {
            if (positionals[0] < 1) {
                std::cerr << "Error: Thread count must be >= 1" << std::endl;
                return 1;
            }
            numThreads = positionals[0];
        }
        if (positionals.size() >= 2) {
            numElements = positionals[1];
            if (numElements < 1) {
                std::cerr << "Error: Number of elements must be >= 1" << std::endl;
                return 1;
            }
        }

        if (!levelsJsonPath.has_value() && levelLoadFillRatio > 0.0) {
            std::cerr << "Error: --levels-json is required when using --level-load-fill-ratio" << std::endl;
            return 1;
        }

        if (levelsJsonPath.has_value()) {
            std::vector<axiom::TRLMap::LevelConfig> mlLevels;
            std::vector<uint32_t> mlWeights;
            if (!LoadLevelsFromJsonFile(levelsJsonPath.value(), &mlLevels, &mlWeights)) {
                std::cerr << "Error: failed to load or parse --levels-json " << levelsJsonPath.value() << std::endl;
                return 1;
            }
            TestTRLMapMultiLevel(numThreads, numElements, mlLevels, mlWeights, levelLoadFillRatio, levelLoadPollMs,
                                  seed, streamKeys, fpProbes, replenishTest, crossCompactTest);
        } else {
            TestTRLMap(numThreads, numElements);
        }
        return 0;
    }
    
    // Handle --test-trlmap-get
    if (mode == "--test-trlmap-get") {
        int bitSpacePower = 20;
        int numInsertions = 1000;
        int getThreads = 1;
        double getWidenFillRatio = 0.0;
        int getWidenPollMs = 100;
        bool verifyWithRefMap = true;
        uint8_t lookaheadBits = 3;
        uint16_t maxValue = 63;
        std::optional<uint64_t> seed = std::nullopt;
        std::optional<std::string> levelsJsonPath;
        std::vector<std::string> levelCsvSpecs;

        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];

            if (arg == "--no-verify") {
                verifyWithRefMap = false;
            } else if (arg == "--levels-json" || arg == "--level-json") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --levels-json requires a path" << std::endl;
                    return 1;
                }
                levelsJsonPath = std::string(argv[++i]);
            } else if (arg == "--level") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --level requires bsp,la,vb,vmin,vmax,weight" << std::endl;
                    return 1;
                }
                levelCsvSpecs.push_back(argv[++i]);
            } else if (arg == "--bit-space-power" || arg == "-b") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --bit-space-power requires a value" << std::endl;
                    return 1;
                }
                bitSpacePower = std::atoi(argv[++i]);
                if (bitSpacePower < 1 || bitSpacePower > 63) {
                    std::cerr << "Error: Bit space power must be between 1 and 63" << std::endl;
                    return 1;
                }
            } else if (arg == "--num-insertions" || arg == "-n") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --num-insertions requires a value" << std::endl;
                    return 1;
                }
                numInsertions = std::atoi(argv[++i]);
                if (numInsertions < 1) {
                    std::cerr << "Error: Number of insertions must be >= 1" << std::endl;
                    return 1;
                }
            } else if (arg == "--lookahead-bits" || arg == "-l") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --lookahead-bits requires a value" << std::endl;
                    return 1;
                }
                int lookaheadBitsInt = std::atoi(argv[++i]);
                if (lookaheadBitsInt < 1 || lookaheadBitsInt > 255) {
                    std::cerr << "Error: Lookahead bits must be between 1 and 255" << std::endl;
                    return 1;
                }
                lookaheadBits = static_cast<uint8_t>(lookaheadBitsInt);
            } else if (arg == "--max-value" || arg == "-m") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --max-value requires a value" << std::endl;
                    return 1;
                }
                int maxValueInt = std::atoi(argv[++i]);
                if (maxValueInt < 1 || maxValueInt > 65535) {
                    std::cerr << "Error: Max value must be between 1 and 65535" << std::endl;
                    return 1;
                }
                maxValue = static_cast<uint16_t>(maxValueInt);
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --seed requires a value" << std::endl;
                    return 1;
                }
                seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            } else if (arg == "--get-threads") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --get-threads requires a value" << std::endl;
                    return 1;
                }
                getThreads = std::atoi(argv[++i]);
                if (getThreads < 1) {
                    std::cerr << "Error: --get-threads must be >= 1" << std::endl;
                    return 1;
                }
                if (getThreads > 4096) {
                    std::cerr << "Error: --get-threads too large (max 4096)" << std::endl;
                    return 1;
                }
            } else if (arg == "--level-load-fill-ratio") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --level-load-fill-ratio requires a value" << std::endl;
                    return 1;
                }
                getWidenFillRatio = std::atof(argv[++i]);
            } else if (arg == "--level-load-poll-ms") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --level-load-poll-ms requires a value" << std::endl;
                    return 1;
                }
                getWidenPollMs = std::atoi(argv[++i]);
                if (getWidenPollMs < 1) {
                    std::cerr << "Error: --level-load-poll-ms must be >= 1" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: Unknown argument '" << arg << "'" << std::endl;
                std::cerr << "Usage: --test-trlmap-get [--levels-json path | --level CSV ...] [--num-insertions N] [--seed N] [--get-threads T] [--no-verify] [--level-load-fill-ratio R] [--level-load-poll-ms M]" << std::endl;
                std::cerr << "   or: --test-trlmap-get [--bit-space-power N] [--num-insertions N] [--lookahead-bits N] [--max-value N] [--seed N] [--get-threads T] [--no-verify]" << std::endl;
                std::cerr << "  --no-verify: skip reference map and verification; one Get per insertion (pairs order); discard Get results (saves memory)." << std::endl;
                return 1;
            }
        }

        const bool multiFromJson = levelsJsonPath.has_value();
        const bool multiFromFlags = !levelCsvSpecs.empty();
        if (multiFromJson && multiFromFlags) {
            std::cerr << "Error: use either --levels-json or --level, not both" << std::endl;
            return 1;
        }
        if (multiFromJson || multiFromFlags) {
            std::vector<axiom::TRLMap::LevelConfig> mlLevels;
            std::vector<uint32_t> mlWeights;
            if (multiFromJson) {
                if (!LoadLevelsFromJsonFile(levelsJsonPath.value(), &mlLevels, &mlWeights)) {
                    std::cerr << "Error: failed to load or parse --levels-json " << levelsJsonPath.value() << std::endl;
                    return 1;
                }
            } else {
                for (const std::string& csv : levelCsvSpecs) {
                    axiom::TRLMap::LevelConfig c;
                    uint32_t w = 0;
                    if (!ParseLevelCsv(csv, &c, &w)) {
                        std::cerr << "Error: invalid --level line (expect bsp,la,vb,vmin,vmax,weight): " << csv
                                  << std::endl;
                        return 1;
                    }
                    mlLevels.push_back(c);
                    mlWeights.push_back(w);
                }
            }
            try {
                TestTRLMapGetMultiLevel(mlLevels, mlWeights, numInsertions, seed, getThreads, verifyWithRefMap,
                                        getWidenFillRatio, getWidenPollMs);
            } catch (const std::exception& e) {
                std::cerr << "Error: " << e.what() << std::endl;
                return 1;
            }
            return 0;
        }

        TestTRLMapGet(bitSpacePower, numInsertions, lookaheadBits, maxValue, seed, getThreads, verifyWithRefMap);
        return 0;
    }

    // Handle --test-trlmap-get-negative (Get on keys that were never inserted)
    if (mode == "--test-trlmap-get-negative") {
        int bitSpacePower = 20;
        int numInsertions = 1000;
        int numProbes = -1;
        uint8_t lookaheadBits = 3;
        uint16_t maxValue = 63;
        std::optional<uint64_t> seed = std::nullopt;
        std::optional<std::string> levelsJsonPath;
        std::vector<std::string> levelCsvSpecs;

        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];

            if (arg == "--levels-json" || arg == "--level-json") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --levels-json requires a path" << std::endl;
                    return 1;
                }
                levelsJsonPath = std::string(argv[++i]);
            } else if (arg == "--level") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --level requires bsp,la,vb,vmin,vmax,weight" << std::endl;
                    return 1;
                }
                levelCsvSpecs.push_back(argv[++i]);
            } else if (arg == "--bit-space-power" || arg == "-b") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --bit-space-power requires a value" << std::endl;
                    return 1;
                }
                bitSpacePower = std::atoi(argv[++i]);
                if (bitSpacePower < 1 || bitSpacePower > 63) {
                    std::cerr << "Error: Bit space power must be between 1 and 63" << std::endl;
                    return 1;
                }
            } else if (arg == "--num-insertions" || arg == "-n") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --num-insertions requires a value" << std::endl;
                    return 1;
                }
                numInsertions = std::atoi(argv[++i]);
                if (numInsertions < 1) {
                    std::cerr << "Error: Number of insertions must be >= 1" << std::endl;
                    return 1;
                }
            } else if (arg == "--num-probes") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --num-probes requires a value" << std::endl;
                    return 1;
                }
                numProbes = std::atoi(argv[++i]);
                if (numProbes < 1) {
                    std::cerr << "Error: --num-probes must be >= 1" << std::endl;
                    return 1;
                }
            } else if (arg == "--lookahead-bits" || arg == "-l") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --lookahead-bits requires a value" << std::endl;
                    return 1;
                }
                int lookaheadBitsInt = std::atoi(argv[++i]);
                if (lookaheadBitsInt < 1 || lookaheadBitsInt > 255) {
                    std::cerr << "Error: Lookahead bits must be between 1 and 255" << std::endl;
                    return 1;
                }
                lookaheadBits = static_cast<uint8_t>(lookaheadBitsInt);
            } else if (arg == "--max-value" || arg == "-m") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --max-value requires a value" << std::endl;
                    return 1;
                }
                int maxValueInt = std::atoi(argv[++i]);
                if (maxValueInt < 1 || maxValueInt > 65535) {
                    std::cerr << "Error: Max value must be between 1 and 65535" << std::endl;
                    return 1;
                }
                maxValue = static_cast<uint16_t>(maxValueInt);
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --seed requires a value" << std::endl;
                    return 1;
                }
                seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            } else {
                std::cerr << "Error: Unknown argument '" << arg << "'" << std::endl;
                std::cerr << "Usage: --test-trlmap-get-negative [--levels-json path | --level CSV ...] [--num-insertions N] [--num-probes N] [--seed N]"
                          << std::endl;
                std::cerr << "   or: --test-trlmap-get-negative [--bit-space-power N] [--num-insertions N] [--num-probes N] [--lookahead-bits N] [--max-value N] [--seed N]"
                          << std::endl;
                return 1;
            }
        }

        if (numProbes < 0) numProbes = numInsertions;

        const bool multiFromJson = levelsJsonPath.has_value();
        const bool multiFromFlags = !levelCsvSpecs.empty();
        if (multiFromJson && multiFromFlags) {
            std::cerr << "Error: use either --levels-json or --level, not both" << std::endl;
            return 1;
        }
        if (multiFromJson || multiFromFlags) {
            std::vector<axiom::TRLMap::LevelConfig> mlLevels;
            std::vector<uint32_t> mlWeights;
            if (multiFromJson) {
                if (!LoadLevelsFromJsonFile(levelsJsonPath.value(), &mlLevels, &mlWeights)) {
                    std::cerr << "Error: failed to load or parse --levels-json " << levelsJsonPath.value() << std::endl;
                    return 1;
                }
            } else {
                for (const std::string& csv : levelCsvSpecs) {
                    axiom::TRLMap::LevelConfig c;
                    uint32_t w = 0;
                    if (!ParseLevelCsv(csv, &c, &w)) {
                        std::cerr << "Error: invalid --level line (expect bsp,la,vb,vmin,vmax,weight): " << csv
                                  << std::endl;
                        return 1;
                    }
                    mlLevels.push_back(c);
                    mlWeights.push_back(w);
                }
            }
            try {
                TestTRLMapGetNegativeKeysMultiLevel(mlLevels, mlWeights, numInsertions, numProbes, seed);
            } catch (const std::exception& e) {
                std::cerr << "Error: " << e.what() << std::endl;
                return 1;
            }
            return 0;
        }

        TestTRLMapGetNegativeKeys(bitSpacePower, numInsertions, numProbes, lookaheadBits, maxValue, seed);
        return 0;
    }
    
    // Handle --test-insertion
    if (mode == "--test-insertion") {
        int numThreads = 1;
        int kvPairsPerThread = 1000;
        size_t walMaxBytes = 64 * 1024; // 64 KB default
        size_t walMaxEntries = 1000;
        
        if (argc > 2) {
            numThreads = std::atoi(argv[2]);
            if (numThreads < 1) {
                std::cerr << "Error: Thread count must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 3) {
            kvPairsPerThread = std::atoi(argv[3]);
            if (kvPairsPerThread < 1) {
                std::cerr << "Error: Key-value pairs per thread must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 4) {
            walMaxBytes = static_cast<size_t>(std::atoi(argv[4]));
            if (walMaxBytes < 1) {
                std::cerr << "Error: WAL max bytes must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 5) {
            walMaxEntries = static_cast<size_t>(std::atoi(argv[5]));
            if (walMaxEntries < 1) {
                std::cerr << "Error: WAL max entries must be >= 1" << std::endl;
                return 1;
            }
        }
        
        std::optional<uint64_t> seed = std::nullopt;
        if (argc > 6) {
            seed = static_cast<uint64_t>(std::strtoull(argv[6], nullptr, 10));
        }
        
        size_t numKeysToDump = 0;
        if (argc > 7) {
            numKeysToDump = static_cast<size_t>(std::atoi(argv[7]));
        }
        
        TestInsertion(numThreads, kvPairsPerThread, walMaxBytes, walMaxEntries, seed, numKeysToDump);
        return 0;
    }
    
    // Handle --test-get
    if (mode == "--test-get") {
        int numThreads = 1;
        int getsPerThread = 1000;
        
        if (argc > 2) {
            numThreads = std::atoi(argv[2]);
            if (numThreads < 1) {
                std::cerr << "Error: Thread count must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 3) {
            getsPerThread = std::atoi(argv[3]);
            if (getsPerThread < 1) {
                std::cerr << "Error: Get operations per thread must be >= 1" << std::endl;
                return 1;
            }
        }
        
        std::optional<uint64_t> seed = std::nullopt;
        if (argc > 4) {
            seed = static_cast<uint64_t>(std::strtoull(argv[4], nullptr, 10));
        }
        
        size_t numKeysToDump = 0;
        if (argc > 5) {
            numKeysToDump = static_cast<size_t>(std::atoi(argv[5]));
        }
        
        TestGet(numThreads, getsPerThread, seed, numKeysToDump);
        return 0;
    }
    
    // Handle --test-trlmap-persistence
    if (mode == "--test-trlmap-persistence") {
        const std::string data_dir = "build/test-data";
        bool clear_data = false;
        uint64_t seed = 42;
        int bit_space_power = 16;
        int lookahead_bits = 3;
        int value_bits = 6;
        int num_insertions = 26215;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            if (arg == "--clear-data") {
                clear_data = true;
            } else if (arg == "--num-insertions" || arg == "-n") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --num-insertions requires a value" << std::endl;
                    return 1;
                }
                num_insertions = std::atoi(argv[++i]);
                if (num_insertions < 1) {
                    std::cerr << "Error: Num insertions must be >= 1" << std::endl;
                    return 1;
                }
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --seed requires a value" << std::endl;
                    return 1;
                }
                seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            } else if (arg == "--bit-space-power" || arg == "-b") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --bit-space-power requires a value" << std::endl;
                    return 1;
                }
                bit_space_power = std::atoi(argv[++i]);
                if (bit_space_power < 1 || bit_space_power > 63) {
                    std::cerr << "Error: Bit space power must be between 1 and 63" << std::endl;
                    return 1;
                }
            } else if (arg == "--lookahead-bits" || arg == "-l") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --lookahead-bits requires a value" << std::endl;
                    return 1;
                }
                lookahead_bits = std::atoi(argv[++i]);
                if (lookahead_bits < 1 || lookahead_bits > 255) {
                    std::cerr << "Error: Lookahead bits must be between 1 and 255" << std::endl;
                    return 1;
                }
            } else if (arg == "--value-bits" || arg == "-v") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --value-bits requires a value" << std::endl;
                    return 1;
                }
                value_bits = std::atoi(argv[++i]);
                if (value_bits < 1 || value_bits > 16) {
                    std::cerr << "Error: Value bits must be between 1 and 16" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: Unknown argument '" << arg << "'" << std::endl;
                std::cerr << "Usage: --test-trlmap-persistence [--clear-data] [--seed N] [--bit-space-power N] [--lookahead-bits N] [--value-bits N] [--num-insertions N]" << std::endl;
                return 1;
            }
        }
        if (clear_data) {
            std::error_code ec;
            if (axiom::storage::fs::exists(data_dir, ec)) {
                std::filesystem::remove_all(data_dir, ec);
                if (ec) {
                    std::cerr << "Warning: could not clear data directory: " << ec.message() << std::endl;
                }
            }
            axiom::storage::fs::create_directories(data_dir, ec);
            if (ec) {
                std::cerr << "Error: could not create data directory: " << ec.message() << std::endl;
                return 1;
            }
            std::cout << "Cleared data directory: " << data_dir << std::endl;
        }
        // TRLMap persistence test: insert -> ForceFlush -> TRLMap Get; Shutdown; reopen -> TRLMap Get; compare
        std::cout << "=== TRLMap Persistence Test ===" << std::endl;
        std::cout << "Data directory: " << data_dir << std::endl;
        std::cout << "Seed: " << seed << ", insertions: " << num_insertions << std::endl;
        std::cout << "TRLMap: bit-space 2^" << bit_space_power << ", lookahead " << lookahead_bits << " bits, value " << value_bits << " bits" << std::endl;
        axiom::DatabaseConfig config;
        config.data_directory = data_dir;
        config.num_memtables = 4;
        config.max_memtable_size = 64 * 1024 * 1024;
        config.pages_before_flush = 16;
        config.num_flush_threads = 1;
        config.trlmap_bit_space_power = bit_space_power;
        config.trlmap_lookahead_bits = lookahead_bits;
        config.trlmap_value_bits = value_bits;
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> keyLenDist(24, 40);  // match other TRLMap tests (--test-trlmap, --test-trlmap-get)
        std::uniform_int_distribution<int> valueLenDist(16, 256);
        std::uniform_int_distribution<uint8_t> byteDist(0, 255);
        std::vector<std::vector<uint8_t>> inserted_keys;
        inserted_keys.reserve(num_insertions);
        axiom::Database db1(config);
        std::uniform_int_distribution<uint16_t> pseudoTrlmapValueDist(1, static_cast<uint16_t>((1 << value_bits) - 1));
        for (int i = 0; i < num_insertions; i++) {
            int keyLen = keyLenDist(rng);
            std::vector<uint8_t> key(keyLen);
            for (int j = 0; j < keyLen; j++) key[j] = byteDist(rng);
            int valueLen = valueLenDist(rng);
            std::vector<uint8_t> value(valueLen);
            for (int j = 0; j < valueLen; j++) value[j] = byteDist(rng);
            (void) pseudoTrlmapValueDist(rng);
            std::error_code err = db1.Put(key.data(), key.size(), value.data(), value.size());
            if (err) {
                std::cerr << "Put failed at i=" << i << std::endl;
                return 1;
            }
            inserted_keys.push_back(std::move(key));
        }
        std::cout << "Phase 1: ForceFlush..." << std::endl;
        db1.ForceFlush();
        axiom::TRLMap* trl1 = db1.GetTRLMap();
        if (!trl1) {
            std::cerr << "GetTRLMap() returned null" << std::endl;
            return 1;
        }
        const uint64_t phase1_distinct = trl1->GetDistinctHashEstimate();
        std::map<std::vector<uint8_t>, std::vector<uint16_t>> phase1_results;
        int phase1_keys_with_one = 0;
        int phase1_total_values = 0;
        for (size_t ki = 0; ki < inserted_keys.size(); ki++) {
            const auto& key = inserted_keys[ki];
            std::vector<uint16_t> got = trl1->Get(key.data(), key.size());
            std::sort(got.begin(), got.end());
            phase1_results[key] = got;
            if (!got.empty()) phase1_keys_with_one++;
            phase1_total_values += static_cast<int>(got.size());
            // if (got.size() > 1) {
            //     std::cout << "  [before close] key index " << ki << " (length " << key.size() << ") returned " << got.size() << " values:";
            //     for (uint16_t v : got) std::cout << " " << v;
            //     std::cout << std::endl;
            // }
        }
        const int total_keys_p1 = static_cast<int>(inserted_keys.size());
        std::cout << "Before close — TRLMap Get stats:" << std::endl;
        std::cout << "  Keys with at least one value: " << phase1_keys_with_one << " / " << total_keys_p1
                  << " (" << (total_keys_p1 ? (100.0 * phase1_keys_with_one / total_keys_p1) : 0) << "%)" << std::endl;
        std::cout << "  Total values returned: " << phase1_total_values << std::endl;
        db1.Shutdown();
        std::cout << "Phase 2: Reopen database (TRLMap Replay from .trl)..." << std::endl;
        axiom::Database db2(config);
        axiom::TRLMap* trl2 = db2.GetTRLMap();
        if (!trl2) {
            std::cerr << "GetTRLMap() returned null after reopen" << std::endl;
            return 1;
        }
        const uint64_t phase2_distinct = trl2->GetDistinctHashEstimate();
        const uint64_t distinct_tolerance = std::max<uint64_t>(
            2, static_cast<uint64_t>(std::ceil(phase1_distinct * 0.03)));
        const uint64_t distinct_delta = phase1_distinct > phase2_distinct
            ? phase1_distinct - phase2_distinct
            : phase2_distinct - phase1_distinct;
        if (phase1_distinct == 0 || phase2_distinct == 0 ||
            distinct_delta > distinct_tolerance) {
            std::cerr << "TRLMap distinct-hash recovery FAILED: before="
                      << phase1_distinct << " after=" << phase2_distinct
                      << " tolerance=" << distinct_tolerance << std::endl;
            return 1;
        }
        std::cout << "  Distinct-hash estimate before/after replay: "
                  << phase1_distinct << " / " << phase2_distinct << std::endl;
        int mismatches = 0;
        int keys_with_at_least_one = 0;
        int total_values_returned = 0;
        for (size_t ki = 0; ki < inserted_keys.size(); ki++) {
            const auto& key = inserted_keys[ki];
            std::vector<uint16_t> got = trl2->Get(key.data(), key.size());
            std::sort(got.begin(), got.end());
            if (!got.empty()) keys_with_at_least_one++;
            total_values_returned += static_cast<int>(got.size());
            // if (got.size() > 1) {
            //     std::cout << "  [after reopen] key index " << ki << " (length " << key.size() << ") returned " << got.size() << " values:";
            //     for (uint16_t v : got) std::cout << " " << v;
            //     std::cout << std::endl;
            // }
            auto it = phase1_results.find(key);
            if (it == phase1_results.end()) { mismatches++; continue; }
            if (got != it->second) mismatches++;
        }
        const int total_keys = static_cast<int>(inserted_keys.size());
        std::cout << "After reopen — TRLMap Get stats:" << std::endl;
        std::cout << "  Keys with at least one value: " << keys_with_at_least_one << " / " << total_keys
                  << " (" << (total_keys ? (100.0 * keys_with_at_least_one / total_keys) : 0) << "%)" << std::endl;
        std::cout << "  Total values returned: " << total_values_returned << std::endl;
        db2.Shutdown();
        if (mismatches == 0) {
            std::cout << "TRLMap persistence test PASSED (" << inserted_keys.size() << " keys match after reopen)." << std::endl;
            return 0;
        } else {
            std::cerr << "TRLMap persistence test FAILED: " << mismatches << " key(s) had mismatched Get results after reopen." << std::endl;
            return 1;
        }
    }

    // TRLMap concurrency torture: miniature of the sweep lifecycle, pinned to
    // few chunks. Writers cycle values through NOTIFY -> batch-INSERT -> LIVE
    // -> batch-REMOVE -> FREE (id recycling); a verifier continuously checks
    // every LIVE value's hashes via GetByHash. A missing candidate for a LIVE
    // (hash,value) is impossible by design => any miss is the ft4 corruption.
    // --find-hash <hex> --data-dir <dir>: which run (if any) physically holds the
    // key whose XXH3 equals <hex>? Answers the one question the reproducing
    // build's own [miss-now] dump leaves open -- if the key is ABSENT from every
    // run, the row was lost by the write path and the index is innocent; if it is
    // PRESENT while [miss-now] showed cands=[ ], the route was destroyed.
    // Separate process by design: the reproducing binary must not be recompiled
    // (instrumentation suppresses the bug).
    if (mode == "--find-hash") {
        uint64_t want = 0;
        std::string dir = "build/churn-data";
        for (int i = 2; i < argc; i++) {
            std::string a = argv[i];
            if (a == "--find-hash" && i + 1 < argc) want = std::stoull(argv[++i], nullptr, 16);
            else if (a == "--data-dir" && i + 1 < argc) dir = argv[++i];
            else if (want == 0) want = std::stoull(a, nullptr, 16);
        }
        if (want == 0) { std::cerr << "usage: --find-hash <hex> [--data-dir <dir>]\n"; return 2; }
        std::cout << "searching " << dir << " for hash " << std::hex << want << std::dec << std::endl;
        namespace fs = std::filesystem;
        uint64_t scanned = 0; bool found = false;
        for (const auto& ent : fs::directory_iterator(dir)) {
            if (ent.path().extension() != ".vpmeta") continue;
            const std::string bid = ent.path().stem().string();
            std::vector<std::string> ssts;
            for (const auto& e2 : fs::directory_iterator(dir)) {
                const std::string fn = e2.path().filename().string();
                if (fn.size() > 4 && fn.rfind(bid + "-", 0) == 0 &&
                    e2.path().extension() == ".sst")
                    ssts.push_back(e2.path().string());
            }
            std::sort(ssts.begin(), ssts.end());
            if (ssts.empty()) continue;
            axiom::SortedRunReader rd;
            if (!rd.Open(ssts, ent.path().string())) continue;
            std::vector<uint8_t> k2, v2;
            while (rd.Next(k2, v2)) {
                scanned++;
                if (XXH3_64bits(k2.data(), k2.size()) != want) continue;
                uint64_t idx = 0;
                if (k2.size() >= 8)
                    for (size_t j = k2.size() - 8; j < k2.size(); j++) idx = (idx << 8) | k2[j];
                std::cout << "FOUND in run " << bid << " (key index " << idx
                          << ", keylen " << k2.size() << ")" << std::endl;
                found = true;
            }
        }
        std::cout << (found ? "VERDICT: key IS on disk -> route was destroyed (index bug)"
                            : "VERDICT: key ABSENT from disk -> write/flush lost the row")
                  << " [scanned " << scanned << " physical KVs]" << std::endl;
        return found ? 0 : 3;
    }

    // --audit-indices --data-dir <dir> [--n <count>]: offline, on a PRESERVED
    // data directory, decide write-loss vs route-loss without needing the
    // victim's hash. make_key encodes each key's index in its last 8 bytes, so
    // scanning every run's physical KVs recovers exactly which indices reached
    // disk. Absent index => the write path lost the row (and entries==disk-KVs
    // still balances, which is why that invariant never caught this). All
    // present => the rows are there and the ROUTES were destroyed.
    if (mode == "--audit-indices") {
        std::string dir = "build/churn-data";
        uint64_t n = 20000000;
        for (int i = 2; i < argc; i++) {
            std::string a = argv[i];
            if (a == "--data-dir" && i + 1 < argc) dir = argv[++i];
            else if (a == "--n" && i + 1 < argc) n = std::stoull(argv[++i]);
        }
        std::vector<bool> seen(n, false);
        namespace fs = std::filesystem;
        uint64_t kvs = 0, oor = 0;
        for (const auto& ent : fs::directory_iterator(dir)) {
            if (ent.path().extension() != ".vpmeta") continue;
            const std::string bid = ent.path().stem().string();
            std::vector<std::string> ssts;
            for (const auto& e2 : fs::directory_iterator(dir)) {
                const std::string fn = e2.path().filename().string();
                if (fn.size() > 4 && fn.rfind(bid + "-", 0) == 0 &&
                    e2.path().extension() == ".sst")
                    ssts.push_back(e2.path().string());
            }
            std::sort(ssts.begin(), ssts.end());
            if (ssts.empty()) continue;
            axiom::SortedRunReader rd;
            if (!rd.Open(ssts, ent.path().string())) continue;
            std::vector<uint8_t> k2, v2;
            while (rd.Next(k2, v2)) {
                kvs++;
                if (k2.size() < 8) continue;
                uint64_t idx = 0;
                for (size_t j = k2.size() - 8; j < k2.size(); j++) idx = (idx << 8) | k2[j];
                if (idx < n) seen[idx] = true; else oor++;
            }
        }
        uint64_t missing = 0;
        std::vector<uint64_t> first;
        for (uint64_t i = 0; i < n; i++)
            if (!seen[i]) { if (++missing <= 20) first.push_back(i); }
        std::cout << "audited " << kvs << " physical KVs across runs in " << dir
                  << " (out-of-range idx " << oor << ")" << std::endl;
        std::cout << "indices ABSENT from disk: " << missing << " of " << n << std::endl;
        for (uint64_t i : first) std::cout << "  absent idx " << i << std::endl;
        std::cout << (missing ? "VERDICT: rows are MISSING FROM DISK -> write/flush path lost them"
                              : "VERDICT: every index is on disk -> the ROUTES were destroyed (index bug)")
                  << std::endl;
        return missing ? 3 : 0;
    }

    if (mode == "--test-batch-torture") {
        using axiom::TRLMap;
        uint64_t rounds_target = 300000;
        int writers = 4;
        bool perkey_remove = false, perkey_insert = false, selfcheck = false;
        for (int i = 2; i < argc; i++) {
            std::string a = argv[i];
            if (a == "--rounds" && i + 1 < argc) rounds_target = std::stoull(argv[++i]);
            else if (a == "--writers" && i + 1 < argc) writers = std::stoi(argv[++i]);
            else if (a == "--perkey-remove") perkey_remove = true;
            else if (a == "--perkey-insert") perkey_insert = true;
            else if (a == "--selfcheck") selfcheck = true;
        }
        std::vector<TRLMap::LevelConfig> cfgs;
        auto mk = [&](uint8_t bsp, uint8_t la, uint8_t vb, uint16_t lo, uint16_t hi) {
            TRLMap::LevelConfig cc; cc.bitSpacePower = bsp; cc.lookaheadBits = la;
            cc.valueBits = vb; cc.valueMin = lo; cc.valueMax = hi; cfgs.push_back(cc);
        };
        mk(13, 6, 3, 0, 7);      // K=19 uniform across levels
        mk(14, 5, 3, 8, 15);
        mk(16, 3, 3, 16, 23);    // L2-like: bpe 7, the shape where absorption was seen
        TRLMap trl(cfgs);
        std::mutex mu;                       // protects pool/live bookkeeping
        std::vector<uint16_t> free_pool = {16, 17, 18, 19, 20, 21, 22, 23};
        // gen disambiguates batch INSTANCES: values are recycled, and a
        // liveness recheck that only tests live.count(v) accepts a NEW batch
        // of the same value as proof that an OLD (correctly removed) batch's
        // hash "should" still be readable — a false MISSING whenever the
        // verifier is descheduled long enough for a full recycle turnaround.
        struct LiveVal { std::vector<uint64_t> hashes; uint64_t gen = 0; };
        std::unordered_map<uint16_t, LiveVal> live;   // only FULLY-inserted values
        std::atomic<uint64_t> batch_gen{0};
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> rounds{0}, checks{0};
        std::atomic<long> failures{0};
        // Who-is-doing-what board: on any failure, dump every thread's op.
        struct OpState { std::atomic<int> op{0}; std::atomic<uint16_t> val{0}; };  // 0 idle 1 insert 2 remove
        std::vector<OpState> opstate(16);
        const uint64_t kSlotRange = 2048;    // 2 chunks of the L2-like level
        auto worker = [&](int wid) {
            std::mt19937_64 rng(777 + wid);
            while (!stop.load(std::memory_order_relaxed)) {
                uint16_t v = 0;
                {
                    std::lock_guard<std::mutex> g(mu);
                    if (free_pool.empty()) { continue; }
                    v = free_pool.back(); free_pool.pop_back();
                }
                trl.NotifyBucketCreated(v);
                const size_t n = 4000 + (rng() % 12000);
                std::vector<uint64_t> hs(n);
                for (size_t i = 0; i < n; i++) {
                    const uint64_t slot = rng() % kSlotRange;      // L2 top bits
                    hs[i] = (slot << 48) | (rng() & ((1ULL << 48) - 1));
                }
                {
                    std::vector<uint64_t> tmp = hs;   // PutHashBatch sorts in place
                    opstate[wid].val.store(v); opstate[wid].op.store(1);
                    if (perkey_insert) {
                        for (uint64_t h : tmp) trl.PutHashBatch(&h, 1, v, std::string());
                    } else {
                        trl.PutHashBatch(tmp.data(), tmp.size(), v, std::string());
                    }
                    opstate[wid].op.store(0);
                }
                // Self-check: every hash just inserted must be findable NOW.
                // (Perturbs timing enough to SUPPRESS the race - opt-in only.)
                for (size_t i = 0; selfcheck && i < hs.size(); i += 7) {
                    auto cands = trl.GetByHash(hs[i]);
                    bool ok = false;
                    for (uint16_t cc2 : cands) if (cc2 == v) { ok = true; break; }
                    if (!ok) {
                        long f = failures.fetch_add(1) + 1;
                        std::ostringstream os;
                        os << "[torture] POST-INSERT-MISS v=" << v << " hash=" << std::hex
                           << hs[i] << std::dec << " round=" << rounds.load() << " others=[";
                        for (int t2 = 0; t2 < writers; t2++)
                            if (t2 != wid && opstate[t2].op.load() != 0)
                                os << " w" << t2 << (opstate[t2].op.load() == 1 ? ":ins:" : ":rem:")
                                   << opstate[t2].val.load();
                        os << " ]\n  rawscan:" << trl.DebugScanChunkForHash(hs[i]) << "\n";
                        std::cerr << os.str();
                        if (f >= 5) stop.store(true);
                        break;
                    }
                }
                {
                    std::lock_guard<std::mutex> g(mu);
                    live[v].hashes = hs;              // now LIVE (verifier may check)
                    live[v].gen = batch_gen.fetch_add(1) + 1;
                }
                for (int spin = 0; spin < 3 && !stop.load(std::memory_order_relaxed); spin++)
                    std::this_thread::yield();
                {
                    std::lock_guard<std::mutex> g(mu);
                    live.erase(v);                    // leaving LIVE before removal
                }
                std::vector<uint16_t> vals = {v};
                opstate[wid].val.store(v); opstate[wid].op.store(2);
                if (perkey_remove) {
                    for (uint64_t h : hs) trl.RemoveRoutesByHash(h, vals);
                } else {
                    trl.RemoveRoutesByHashBatch(hs.data(), hs.size(), vals);
                }
                opstate[wid].op.store(0);
                {
                    std::lock_guard<std::mutex> g(mu);
                    free_pool.push_back(v);           // id recycled
                }
                rounds.fetch_add(1, std::memory_order_relaxed);
            }
        };
        auto verifier = [&]() {
            std::mt19937_64 rng(31337);
            while (!stop.load(std::memory_order_relaxed)) {
                uint16_t v = 0; std::vector<uint64_t> snap; uint64_t snap_gen = 0;
                {
                    std::lock_guard<std::mutex> g(mu);
                    if (live.empty()) { continue; }
                    auto it = live.begin();
                    std::advance(it, rng() % live.size());
                    v = it->first; snap = it->second.hashes; snap_gen = it->second.gen;
                }
                size_t probes = 0, missing = 0; uint64_t bad_hash = 0;
                std::string instant_scan, instant_ops;
                for (size_t t = 0; t < 200 && t < snap.size(); t++) {
                    const uint64_t h = snap[rng() % snap.size()];
                    // Re-check v is STILL live before judging (remove may have begun).
                    auto cands = trl.GetByHash(h);
                    bool found = false;
                    for (uint16_t c : cands) if (c == v) { found = true; break; }
                    probes++;
                    if (!found) {
                        // Capture the op board and chunk state at the instant of
                        // the miss, BEFORE the liveness recheck — the batch
                        // lifecycle is only a few yields long, so a deferred
                        // scan always lands after the batch's own removal.
                        std::ostringstream ob;
                        for (int t2 = 0; t2 < writers; t2++)
                            if (opstate[t2].op.load() != 0)
                                ob << " w" << t2 << (opstate[t2].op.load() == 1 ? ":ins:" : ":rem:")
                                   << opstate[t2].val.load();
                        std::string scan_now = trl.DebugScanChunkForHash(h);
                        std::lock_guard<std::mutex> g(mu);
                        auto lit = live.find(v);
                        if (lit != live.end() && lit->second.gen == snap_gen) {
                            missing++; bad_hash = h;
                            instant_scan = std::move(scan_now);
                            instant_ops = ob.str();
                        }
                    }
                }
                checks.fetch_add(probes, std::memory_order_relaxed);
                if (missing > 0) {
                    long f = failures.fetch_add(1) + 1;
                    std::ostringstream os;
                    os << "[torture] MISSING v=" << v << " count=" << missing
                       << "/" << probes << " hash=" << std::hex << bad_hash << std::dec
                       << " round=" << rounds.load() << " ops=[" << instant_ops
                       << " ]\n  instant-scan:" << instant_scan << "\n  late-scan:"
                       << trl.DebugScanChunkForHash(bad_hash) << "\n";
                    {
                        auto c2 = trl.GetByHash(bad_hash);
                        bool f2 = false;
                        for (uint16_t c : c2) if (c == v) { f2 = true; break; }
                        bool still_live;
                        {
                            std::lock_guard<std::mutex> g(mu);
                            still_live = live.count(v) != 0;
                        }
                        os << "  reprobe=" << (f2 ? "FOUND" : "STILL-MISSING")
                           << " live=" << (still_live ? "yes" : "no") << "\n";
                    }
                    std::cerr << os.str();
                    if (f >= 5) { stop.store(true); }
                }
            }
        };
        std::vector<std::thread> ths;
        for (int w = 0; w < writers; w++) ths.emplace_back(worker, w);
        std::thread vt(verifier);
        auto t0 = std::chrono::steady_clock::now();
        while (!stop.load() && rounds.load() < rounds_target &&
               std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 600.0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            if (rounds.load() % 512 < 8)
                std::cout << "  rounds=" << rounds.load() << " checks=" << checks.load()
                          << " failures=" << failures.load() << std::endl;
        }
        stop.store(true);
        for (auto& t : ths) t.join();
        vt.join();
        std::cout << "torture done: rounds=" << rounds.load() << " checks=" << checks.load()
                  << " failures=" << failures.load() << std::endl;
        return failures.load() ? 1 : 0;
    }

    // Handle --test-sorted-run-reader
    if (mode == "--test-sorted-run-reader") {
        const std::string data_dir = "build/test-data";
        bool clear_data = false;
        uint64_t seed = 42;
        int num_insertions = 8000;
        int min_key_len = 24;
        int max_key_len = 40;
        int min_value_len = 16;
        int max_value_len = 256;
        bool log_entries = false;
        bool dump_mismatch_hex = false;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            if (arg == "--clear-data") {
                clear_data = true;
            } else if (arg == "--num-insertions" || arg == "--insertions" || arg == "-n") {
                if (i + 1 >= argc) { std::cerr << "Error: " << arg << " requires a value" << std::endl; return 1; }
                num_insertions = std::atoi(argv[++i]);
                if (num_insertions < 1) { std::cerr << "Error: insertions must be >= 1" << std::endl; return 1; }
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) { std::cerr << "Error: --seed requires a value" << std::endl; return 1; }
                seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            } else if (arg == "--min-key-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --min-key-len requires a value" << std::endl; return 1; }
                min_key_len = std::atoi(argv[++i]);
                if (min_key_len < 1) { std::cerr << "Error: min-key-len must be >= 1" << std::endl; return 1; }
            } else if (arg == "--max-key-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --max-key-len requires a value" << std::endl; return 1; }
                max_key_len = std::atoi(argv[++i]);
                if (max_key_len < 1) { std::cerr << "Error: max-key-len must be >= 1" << std::endl; return 1; }
            } else if (arg == "--min-value-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --min-value-len requires a value" << std::endl; return 1; }
                min_value_len = std::atoi(argv[++i]);
                if (min_value_len < 1) { std::cerr << "Error: min-value-len must be >= 1" << std::endl; return 1; }
            } else if (arg == "--max-value-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --max-value-len requires a value" << std::endl; return 1; }
                max_value_len = std::atoi(argv[++i]);
                if (max_value_len < 1) { std::cerr << "Error: max-value-len must be >= 1" << std::endl; return 1; }
            } else if (arg == "--log-entries") {
                log_entries = true;
            } else if (arg == "--dump-mismatch-hex") {
                dump_mismatch_hex = true;
            } else {
                std::cerr << "Error: Unknown argument '" << arg << "'" << std::endl;
                return 1;
            }
        }
        if (min_key_len > max_key_len) { std::cerr << "Error: min-key-len must be <= max-key-len" << std::endl; return 1; }
        if (min_value_len > max_value_len) { std::cerr << "Error: min-value-len must be <= max-value-len" << std::endl; return 1; }
        if (clear_data) {
            std::error_code ec;
            if (axiom::storage::fs::exists(data_dir, ec)) {
                std::filesystem::remove_all(data_dir, ec);
                if (ec) {
                    std::cerr << "Warning: could not clear data directory: " << ec.message() << std::endl;
                }
            }
            axiom::storage::fs::create_directories(data_dir, ec);
            if (ec) {
                std::cerr << "Error: could not create data directory: " << ec.message() << std::endl;
                return 1;
            }
            std::cout << "Cleared data directory: " << data_dir << std::endl;
        }
        std::cout << "=== SortedRunReader Test ===" << std::endl;
        std::cout << "Data directory: " << data_dir << ", seed: " << seed << ", insertions: " << num_insertions
                  << ", key len: [" << min_key_len << "," << max_key_len << "], value len: [" << min_value_len << "," << max_value_len << "]" << std::endl;

        axiom::DatabaseConfig config;
        config.data_directory = data_dir;
        config.num_memtables = 4;
        config.max_memtable_size = 64 * 1024 * 1024;
        config.pages_before_flush = 16;
        config.num_flush_threads = 1;
        config.trlmap_bit_space_power = 16;
        config.trlmap_lookahead_bits = 3;
        config.trlmap_value_bits = 6;

        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> keyLenDist(min_key_len, max_key_len);
        std::uniform_int_distribution<int> valueLenDist(min_value_len, max_value_len);
        std::uniform_int_distribution<uint8_t> byteDist(0, 255);

        using KV = std::pair<std::vector<uint8_t>, std::vector<uint8_t>>;
        struct KVSeq { std::vector<uint8_t> key; std::vector<uint8_t> value; int seq; };
        std::vector<KVSeq> inserted;
        inserted.reserve(num_insertions);

        axiom::Database db(config);
        for (int i = 0; i < num_insertions; i++) {
            int key_len = keyLenDist(rng);
            std::vector<uint8_t> key(key_len);
            for (int j = 0; j < key_len; j++) key[j] = byteDist(rng);
            int value_len = valueLenDist(rng);
            std::vector<uint8_t> value(value_len);
            for (int j = 0; j < value_len; j++) value[j] = byteDist(rng);
            std::error_code err = db.Put(key.data(), key.size(), value.data(), value.size());
            if (err) {
                std::cerr << "Put failed at i=" << i << std::endl;
                return 1;
            }
            inserted.push_back({std::move(key), std::move(value), i});
        }
        std::cout << "ForceFlush..." << std::endl;
        db.ForceFlush();
        db.Shutdown();

        // Reference: for each key, keep the (value, seq) with highest sequence number (same as flush).
        std::map<std::vector<uint8_t>, std::pair<std::vector<uint8_t>, int>> ref_by_key;
        for (const KVSeq& e : inserted) {
            auto it = ref_by_key.find(e.key);
            if (it == ref_by_key.end() || e.seq > it->second.second)
                ref_by_key[e.key] = {e.value, e.seq};
        }
        std::vector<KV> reference;
        reference.reserve(ref_by_key.size());
        for (auto& [k, p] : ref_by_key)
            reference.push_back({k, p.first});
        std::sort(reference.begin(), reference.end(), [](const KV& a, const KV& b) { return a.first < b.first; });

        // Discover bucket runs: *.sst grouped by bucket, each bucket has bucket_id-XXXX.sst
        std::map<std::string, std::vector<std::pair<uint64_t, std::string>>> bucket_ssts;
        std::error_code ec;
        for (const auto& entry : axiom::storage::fs::directory_iterator(data_dir, ec)) {
            if (!entry.is_regular_file()) continue;
            std::string name = entry.path().filename().string();
            if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sst") == 0) {
                size_t last_dash = name.rfind('-');
                if (last_dash == std::string::npos) continue;
                std::string bucket_id = name.substr(0, last_dash);
                std::string hex_id = name.substr(last_dash + 1, name.size() - last_dash - 5);
                uint64_t id = 0;
                try { id = std::stoull(hex_id, nullptr, 16); } catch (...) { continue; }
                bucket_ssts[bucket_id].push_back({id, entry.path().string()});
            }
        }
        for (auto& it : bucket_ssts) {
            std::sort(it.second.begin(), it.second.end(),
                [](const std::pair<uint64_t, std::string>& a, const std::pair<uint64_t, std::string>& b) {
                    return a.first < b.first;
                });
        }

        std::cout << "Discovered " << bucket_ssts.size() << " bucket(s), ";
        size_t total_ssts = 0;
        for (const auto& it : bucket_ssts) total_ssts += it.second.size();
        std::cout << total_ssts << " sst file(s) total." << std::endl;

        // Open one reader per bucket (with vpmeta), each primed with first KV.
        struct RunCursor {
            std::unique_ptr<axiom::SortedRunReader> reader;
            std::vector<uint8_t> key, value;
            bool has_current = false;
            bool last_key_spanned_pages = false;
            bool last_value_spanned_pages = false;
        };
        std::vector<RunCursor> cursors;
        for (const auto& [bucket_id, sst_list] : bucket_ssts) {
            std::string vpmeta_path = data_dir + "/" + bucket_id + ".vpmeta";
            if (!axiom::storage::fs::exists(vpmeta_path, ec)) continue;
            std::vector<std::string> sst_paths;
            for (const auto& p : sst_list) sst_paths.push_back(p.second);

            auto reader = std::make_unique<axiom::SortedRunReader>();
            if (!reader->Open(sst_paths, vpmeta_path)) {
                std::cerr << "SortedRunReader::Open failed for bucket " << bucket_id << std::endl;
                return 1;
            }
            if (log_entries) reader->SetEntryLogging(true);
            RunCursor cur;
            cur.reader = std::move(reader);
            cur.has_current = cur.reader->Next(cur.key, cur.value);
            if (cur.has_current) {
                cur.last_key_spanned_pages = cur.reader->LastKeySpannedPages();
                cur.last_value_spanned_pages = cur.reader->LastValueSpannedPages();
            }
            cursors.push_back(std::move(cur));
            std::cout << "  " << bucket_id << ": " << sst_list.size() << " sst(s)." << std::endl;
        }

        // Stream and compare one-by-one against advancing reference position (k-way merge by key).
        size_t ref_index = 0;
        while (true) {
            if (log_entries) std::cerr << "--- item index " << ref_index << " ---" << std::endl;
            size_t best = static_cast<size_t>(-1);
            for (size_t i = 0; i < cursors.size(); i++) {
                if (!cursors[i].has_current) continue;
                if (best == static_cast<size_t>(-1) || cursors[i].key < cursors[best].key)
                    best = i;
            }
            if (best == static_cast<size_t>(-1)) break;

            if (ref_index >= reference.size()) {
                std::cerr << "SortedRunReader test FAILED: stream has more entries than reference (at least " << (ref_index + 1) << ")" << std::endl;
                for (auto& c : cursors) if (c.reader) c.reader->Close();
                return 1;
            }
            const KV& ref = reference[ref_index];
            if (cursors[best].key != ref.first || cursors[best].value != ref.second) {
                std::cerr << "SortedRunReader test FAILED: mismatch at index " << ref_index << std::endl;
                std::cerr << "  ref key.size()=" << ref.first.size() << " value.size()=" << ref.second.size() << std::endl;
                std::cerr << "  run key.size()=" << cursors[best].key.size() << " value.size()=" << cursors[best].value.size() << std::endl;
                std::cerr << "  keys differ=" << (cursors[best].key != ref.first) << " values differ=" << (cursors[best].value != ref.second) << std::endl;
                std::cerr << "  key_spanned_pages=" << cursors[best].last_key_spanned_pages
                          << " value_spanned_pages=" << cursors[best].last_value_spanned_pages << std::endl;
                if (dump_mismatch_hex) {
                    auto dump_hex = [](const std::vector<uint8_t>& v) {
                        std::ostringstream o;
                        o << std::hex << std::setfill('0');
                        for (size_t i = 0; i < v.size(); i++) o << std::setw(2) << static_cast<unsigned>(v[i]);
                        return o.str();
                    };
                    std::cerr << "  ref key hex: " << dump_hex(ref.first) << std::endl;
                    std::cerr << "  ref value hex: " << dump_hex(ref.second) << std::endl;
                    std::cerr << "  run key hex: " << dump_hex(cursors[best].key) << std::endl;
                    std::cerr << "  run value hex: " << dump_hex(cursors[best].value) << std::endl;
                }
                for (auto& c : cursors) if (c.reader) c.reader->Close();
                return 1;
            }
            ref_index++;
            cursors[best].has_current = cursors[best].reader->Next(cursors[best].key, cursors[best].value);
            if (cursors[best].has_current) {
                cursors[best].last_key_spanned_pages = cursors[best].reader->LastKeySpannedPages();
                cursors[best].last_value_spanned_pages = cursors[best].reader->LastValueSpannedPages();
            }
        }

        for (auto& c : cursors) if (c.reader) c.reader->Close();

        if (ref_index != reference.size()) {
            std::cerr << "SortedRunReader test FAILED: reference has " << reference.size()
                      << " entries, stream had " << ref_index << std::endl;
            return 1;
        }
        std::cout << "SortedRunReader test PASSED (" << reference.size() << " entries, "
                  << cursors.size() << " run(s))." << std::endl;
        return 0;
    }

    // Handle --test-churn: steady-state mixed workload. Load a base population,
    // then churn (updates + fresh inserts) while reader threads hammer live keys
    // CONCURRENTLY with flushes and merges. Reports FPR/width/memory trajectory —
    // the regeneration-vs-widening steady state — every report interval.
    if (mode == "--test-churn") {
        const std::string data_dir = "build/churn-data";
        uint64_t seed = 42;
        int64_t load_n = 2000000, churn_ops = 8000000;
        int get_threads = 8, report_s = 10;
        // governor_fill / governor_fpr were BOTH 0, which disables the load-responsive K
        // governor entirely and leaves only the Stage-1 fill-only path. That path is
        // K-PRESERVING by construction: WidenLevelBitspace sets a level's lookahead to
        // k_target - bsp_new where k_target is the max (bsp + lookaheadBits) over existing
        // levels, so every level converges to the max and the max can never rise. K then
        // only ratchets when a NEW level is born carrying a bigger bsp -- i.e. K ends up a
        // function of how many tiers happened to be created, not of entry count.
        //
        // Consequence, measured: with fewer tiers (larger memtables -> 2 levels instead of
        // 4) k_target never ratcheted past its birth value of bsp 14 + la 8 = 22. At ~52M
        // entries K=22 gives 4.2M fingerprints, ~12-way aliasing, and wasted probes per Get
        // went 0.05 -> 2.59. The 4-level config was only safe by accident, because deeper
        // levels dragged k_target to 29-34.
        //
        // The FPR governor is enabled by default. Its K contract is based on
        // distinct key hashes (negative-query hit probability), while physical
        // version-routes are reported separately as mean false candidates and
        // remain the memory-accounting denominator.
        double update_frac = 0.5, widen_ratio = 0.5, narrow_ratio = 0.0,
               governor_fpr = 0.05;
        long long memtable_kb = 512;  // default 512 KB; bump for large runs
        long long max_memtable_kb = 0;  // 0 preserves the adaptive policy's legacy cap
        // 0 = let DatabaseConfig auto-size the shard count (cores, clamped 2..16). This
        // was hardcoded to 2 while the harness ran 8 churn writers, so four writers sat
        // permanently on each shard's exclusive rwlock -- 24.64% of all on-CPU time in
        // pthread_rwlock_wrlock, and a churn rate 68% below what 8 shards delivers.
        long long num_memtables_opt = 0;  // shards per set (per-shard rwlock)
        // compaction_threads 0 = let DatabaseConfig auto-size it (cores/2, clamped 1..8).
        // It was hardcoded to 1 here, which is how every churn measurement in this
        // project came to run one merge thread against --flush-threads 20, with four
        // tiers simultaneously over their merge trigger. Measured cost of that default:
        // 280k vs 499k sustainable overwrite ops/s.
        int compaction_threads = 0, flush_threads = 1;  // bump for large runs
        // Four partitions keep merge CPU and I/O pipelines occupied. With
        // eager provenance removal, P=4 measured 542K churn writes/s versus
        // 485K at P=2 before removal pipelining, structure bit-identical.
        int merge_partitions = 4;
        bool fixed_run_size = false;
        bool skip_verify = false;  // skip the slow post-load/at-rest/empty/structural/invariant scans
        // --hunt-routes: load, quiesce, then assert every loaded key still has
        // at least one TRLMap candidate, and exit. The load-phase loss we are
        // chasing is a MISSING ROUTE, which is an in-memory property -- so this
        // replaces a 230s 20M-Get disk sweep with a seconds-long map sweep and
        // drops churn (which masks victims by overwriting them), the negative
        // sweeps, the structure walk, the ledger and the 32M-KV disk invariant.
        bool hunt_routes = false;
        bool fixed_keyspace = false;  // --fixed-keyspace: pure overwrite, DB size constant (RocksDB Test 5)
        double write_rate_mb = 0.0;   // --write-rate-mb: cap writer bandwidth (RocksDB readwhilewriting uses 2)
        int load_threads = 1;      // concurrent load writers (--load-threads N)
        int churn_threads = 1;     // concurrent churn writers (--churn-threads N); 1 = historical single-threaded churn
        bool no_wal = false;       // bypass WAL (--no-wal): scaling diagnosis / bulk load
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            auto next_val = [&](const char* f) -> long long {
                if (i + 1 >= argc) { std::cerr << f << " needs value" << std::endl; exit(1); }
                return std::stoll(argv[++i]);
            };
            if (arg == "--seed") seed = (uint64_t)next_val("--seed");
            else if (arg == "--load") load_n = next_val("--load");
            else if (arg == "--churn-ops") churn_ops = next_val("--churn-ops");
            else if (arg == "--get-threads") get_threads = (int)next_val("--get-threads");
            else if (arg == "--report-every-s") report_s = (int)next_val("--report-every-s");
            else if (arg == "--update-frac") { if (i+1>=argc) exit(1); update_frac = std::stod(argv[++i]); }
            else if (arg == "--widen-ratio") { if (i+1>=argc) exit(1); widen_ratio = std::stod(argv[++i]); }
            else if (arg == "--narrow-ratio") { if (i+1>=argc) exit(1); narrow_ratio = std::stod(argv[++i]); }
            else if (arg == "--governor-fill") {
                if (i+1>=argc) exit(1);
                ++i;
                std::cerr << "--governor-fill is ignored: level fills follow from "
                             "--governor-fpr and level populations" << std::endl;
            }
            else if (arg == "--governor-fpr") { if (i+1>=argc) exit(1); governor_fpr = std::stod(argv[++i]); }
            else if (arg == "--memtable-mb") memtable_kb = 1024 * next_val("--memtable-mb");
            else if (arg == "--max-memtable-mb")
                max_memtable_kb = 1024 * next_val("--max-memtable-mb");
            else if (arg == "--num-memtables") num_memtables_opt = next_val("--num-memtables");
            else if (arg == "--compaction-threads") compaction_threads = (int)next_val("--compaction-threads");
            else if (arg == "--merge-partitions") merge_partitions = (int)next_val("--merge-partitions");
            // No --tier-depth-anchor: the graded schedule is a function of the live tier
            // COUNT (deepest gets 2, one above 4, the rest k_general), so there is nothing
            // to configure. It was a knob that stopped affecting the schedule and only
            // survived in layout.meta, where a stale value could refuse to open a
            // perfectly compatible directory.
            else if (arg == "--fixed-run-size") fixed_run_size = true;
            else if (arg == "--flush-threads") flush_threads = (int)next_val("--flush-threads");
            else if (arg == "--churn-threads") churn_threads = (int)next_val("--churn-threads");
            else if (arg == "--skip-verify") skip_verify = true;
            else if (arg == "--hunt-routes") hunt_routes = true;
            else if (arg == "--fixed-keyspace") fixed_keyspace = true;
            else if (arg == "--write-rate-mb") { if (i+1>=argc) exit(1); write_rate_mb = std::stod(argv[++i]); }
            else if (arg == "--load-threads") load_threads = (int)next_val("--load-threads");
            else if (arg == "--no-wal") no_wal = true;
            else { std::cerr << "unknown: " << arg << std::endl; return 1; }
        }
        std::error_code ec;
        std::filesystem::remove_all(data_dir, ec);
        if (ec) {
            std::cerr << "cannot clear churn data directory '" << data_dir
                      << "': " << ec.message() << std::endl;
            return 1;
        }
        axiom::storage::fs::create_directories(data_dir, ec);
        if (ec) {
            std::cerr << "cannot create churn data directory '" << data_dir
                      << "': " << ec.message() << std::endl;
            return 1;
        }

        axiom::DatabaseConfig config;
        config.data_directory = data_dir;
        config.num_memtables = (size_t)num_memtables_opt;
        config.max_memtable_size = (size_t)memtable_kb * 1024;
        if (max_memtable_kb != 0) {
            if (max_memtable_kb < memtable_kb) {
                std::cerr << "--max-memtable-mb must be >= --memtable-mb" << std::endl;
                return 1;
            }
            config.max_adaptive_memtable_size =
                static_cast<size_t>(max_memtable_kb) * 1024;
        }
        // SSTable write-buffer size in 4KB pages (64KB default). Overridable for
        // IO-shaping experiments: fio on this device shows 64KB writes cap near
        // 331 MB/s regardless of thread count, while 1MB writes reach ~397 MB/s
        // — block size is the lever here, not concurrency. Must stay a power of
        // 2, divisible by 8, and divide 16384 (validated in FlushMemtables).
        // 64 pages = 256 KiB. Isolated A/B with ONLY this differing (both arms on the
        // decoupled governor, 50M load + 60M fixed-keyspace overwrite):
        //     unit    churn ops/s  dev_wr  TOTAL   read amp   put p99
        //     64KiB       757,422     288    601      0.973      74us
        //     256KiB      989,625     355    659      0.276      53us
        // +30.7% throughput, +23% device writes, read amp 3.5x BETTER, p99 -28%.
        //
        // WHY IT WINS, and why an earlier ABBA said it did not. Throughput is
        // qdepth x io_size / latency, and qdepth sits at ~7-10 of nr_requests=256 --
        // concurrency is pinned (a compaction thread can only claim a tier at/above its
        // merge trigger, so inflight caps at 2-4 regardless of thread count), so
        // bytes-per-IO is the only free multiplier. The read-amp gain is indirect: larger
        // flush units retire memtables faster, leaving fewer L0 runs for each Get to probe.
        //
        // The earlier ABBA measured -2% for 256KiB and I wrote the lever off. That run had
        // ONE compaction thread and no admission control -- a pipeline starved upstream
        // cannot exploit a bigger write unit, so it measured the starvation, not the unit.
        // A device-level fio delta of 5.8% became +30.7% end-to-end once the pipeline could
        // actually feed it.
        config.pages_before_flush = 64;
        if (const char* pbf = std::getenv("AXIOM_PAGES_BEFORE_FLUSH")) {
            const long v = std::atol(pbf);
            if (v > 0) config.pages_before_flush = (size_t)v;
        }
        config.chunk_num_pages = AxiomChunkPages();
        config.zstd_compression_level = 3;
        // WAL write-buffer threshold. Same IO-shaping logic as
        // pages_before_flush: the WAL is ~half of our device bytes and also
        // flushes in 64KB units by default, so it is subject to the same
        // ~331 MB/s small-write cap. Durability is unaffected — the crash
        // window is set by the drainer's 5ms group-fsync interval, not by the
        // buffer size (a full buffer write()s without fsync either way).
        if (const char* wmb = std::getenv("AXIOM_WAL_MAX_BYTES")) {
            const long v = std::atol(wmb);
            if (v > 0) config.wal_max_bytes_threshold = (size_t)v;
        }
        if (const char* wme = std::getenv("AXIOM_WAL_MAX_ENTRIES")) {
            const long v = std::atol(wme);
            if (v > 0) config.wal_max_entries_threshold = (size_t)v;
        }
        // Periodic malloc_trim: ~93% of reported RSS was measured to be glibc
        // free-bin slack (5.21 GB whole-DB delta vs 1.91 GB in_use; one
        // malloc_trim(0) took the delta to 0.358 GB) while routing stayed at
        // ~10 b/k. AXIOM_MALLOC_TRIM_MS=<ms> enables the trim worker.
        if (const char* mt = std::getenv("AXIOM_MALLOC_TRIM_MS")) {
            const long v = std::atol(mt);
            if (v > 0) config.malloc_trim_interval_ms = (size_t)v;
        }
        config.num_flush_threads = flush_threads;
        config.num_compaction_threads = compaction_threads;
        config.merge_partitions = merge_partitions;
        config.size_tiered = true;
        // K_t: one number per logical L0 generation -- id space == merge
        // trigger, so all eight run IDs are used before that generation merges.
        config.k_l0 = 8;
        config.k_general = 8;
        config.fixed_run_size = fixed_run_size;
        // K is the gain of a feedback loop between compaction scheduling and
        // TRLMap insert cost: until tier 0 has K complete runs no merge fires,
        // and while runs accumulate each hash carries more values, so
        // PutHashBatchSection gets more expensive per key and flush slows,
        // which delays the trigger further. Measured: a load where compaction
        // never engaged degraded from 261 to 77 MB/s of writes and then stalled
        // the device dead for 4s, while a load where it engaged at t+8s held
        // 293-390 MB/s. Exposed so the loop gain can be swept.
        if (const char* kv = std::getenv("AXIOM_K_L0")) {
            const long v = std::atol(kv);
            if (v > 0) config.k_l0 = (uint32_t)v;
        }
        if (const char* kv = std::getenv("AXIOM_K_GENERAL")) {
            const long v = std::atol(kv);
            if (v > 0) config.k_general = (uint32_t)v;
        }
        config.trlmap_bit_space_power = 14;
        config.trlmap_lookahead_bits = 8;
        config.trlmap_widen_fill_ratio = widen_ratio;
        config.trlmap_narrow_fill_ratio = narrow_ratio;
        config.trlmap_governor_fpr = governor_fpr;
        // Physical routing entries include superseded versions until their
        // owning runs compact. The strict workload bound is one initial route
        // per loaded key plus one route per churn Put. Using live keys alone
        // made K rise mid-run (29 -> 30), after older fingerprints had already
        // been irreversibly encoded at 29 bits.
        config.trlmap_widen_poll_ms = 50;
        config.compaction_poll_ms = 20;
        config.disable_wal = no_wal;

        std::cout << "=== Churn Test === load " << load_n << ", churn " << churn_ops
                  << " ops (update-frac " << update_frac << "), " << get_threads
                  << " reader thread(s)" << std::endl;
        std::cout << "  RUN_CONFIG load=" << load_n
                  << " churn_ops=" << churn_ops
                  << " fixed_keyspace=" << (fixed_keyspace ? 1 : 0)
                  << " load_threads=" << load_threads
                  << " churn_threads=" << churn_threads
                  << " get_threads=" << get_threads
                  << " flush_threads_requested=" << flush_threads
                  << " flush_threads_effective="
                  << std::min<uint32_t>(static_cast<uint32_t>(std::max(1, flush_threads)),
                                        config.k_l0)
                  << " compaction_threads=" << compaction_threads
                  << " memtable_bytes=" << config.max_memtable_size
                  << " max_adaptive_memtable_bytes="
                  << config.max_adaptive_memtable_size
                  << " target_query_fpr=" << config.trlmap_governor_fpr
                  << " k_policy=adaptive-distinct-hash-cardinality"
                  << " lazy_segments="
                  << (std::getenv("AXIOM_TRLMAP_LAZY_SEGS") ? 1 : 0)
                  << " structural_validation="
                  << (std::getenv("AXIOM_TRLMAP_VALIDATE") ? 1 : 0)
                  << " verification=" << (skip_verify ? "skipped" : "full")
                  << std::endl;
        axiom::Database db(config);
        const int key_len = 24;
        std::mt19937_64 rng(seed);
        std::uniform_int_distribution<uint32_t> byteDist(0, 255);
        std::uniform_int_distribution<int> valueLenDist(16, 128);
        auto make_key = [&](uint64_t counter, std::mt19937_64& r) {
            std::vector<uint8_t> key(key_len);
            for (int j = 0; j < key_len - 8; j++) key[j] = (uint8_t)byteDist(r);
            for (int j = 0; j < 8; j++) key[key_len - 8 + j] = (uint8_t)(counter >> (8 * (7 - j)));
            return key;
        };
        // FLAT ARENA key store — one contiguous buffer at a fixed stride, NOT a
        // vector per key. Keys are fixed-length, so per-key heap vectors bought
        // nothing and cost ~64-90 B each (24 B header + separately malloc'd
        // payload + allocator overhead): the 1B run was OOM-KILLED at 97 GB anon
        // RSS inside the pre-generation loop, before the DB wrote a byte, on a
        // key store the arena holds in 48 GB. Same lock-free contract as the
        // old vector-of-vectors: the arena never reallocates after build,
        // readers only index it. Declared before do_put (its parameter type).
        struct KeyStore {
            std::vector<uint8_t> arena;
            size_t klen = 0;
            struct Ref {
                const uint8_t* ptr;
                size_t len;
                const uint8_t* data() const { return ptr; }
                size_t size() const { return len; }
                uint8_t operator[](size_t i) const { return ptr[i]; }
            };
            Ref operator[](size_t i) const { return {arena.data() + i * klen, klen}; }
            size_t size() const { return klen ? arena.size() / klen : 0; }
        };
        auto do_put = [&](KeyStore::Ref key, std::mt19937_64& r) {
            // Local distributions: the shared ones are formally stateful, and
            // do_put now runs from concurrent loader threads.
            std::uniform_int_distribution<int> vld(16, 128);
            int vl = vld(r);
            // HARNESS COST, not database cost. This allocated a fresh vector per
            // Put (~800k malloc/free per second at steady state) and drew every
            // byte through a uniform_int_distribution -- measured 5.55% of ALL
            // cpu in this lambda while the DB itself was cpu-starved at 7.4 of 8
            // cores, so the benchmark was suppressing the throughput it exists
            // to measure. Reuse a per-thread buffer and take bytes straight from
            // the engine.
            //
            // ONE r() call per byte is deliberate: uniform_int_distribution<int>
            // (0,255) over a 64-bit engine consumes exactly one draw (256 divides
            // 2^64 with no rejection), so this preserves the RNG DRAW COUNT and
            // therefore the downstream keys[r() % n] selection stream. Value
            // bytes differ; which keys get touched does not, so runs stay
            // comparable across this change.
            static thread_local std::vector<uint8_t> value;
            value.resize(static_cast<size_t>(vl));
            for (int j = 0; j < vl; j++) value[static_cast<size_t>(j)] = (uint8_t)(r() & 0xFFu);
            std::error_code err = db.Put(key.data(), key.size(), value.data(), value.size());
            if (err) { std::cerr << "Put failed" << std::endl; exit(1); }
        };
        // keys_ are append-only; readers index [0, live_count) — safe without locks
        // as long as capacity never reallocates: reserve the max up front.
        //
        // FLAT ARENA, one contiguous buffer at a fixed stride — NOT a vector per
        // key. Keys are fixed-length (key_len), so per-key heap vectors bought
        // nothing and cost ~64-90 B each (24 B header + separately malloc'd
        // payload + allocator overhead): the 1B run was OOM-KILLED at 97 GB anon
        // RSS inside the pre-generation loop, before the DB wrote a byte, on a
        // key store the arena holds in 24 GB. Same lock-free contract: the
        // arena never reallocates after build, readers only index it.
        KeyStore keys;
        std::atomic<uint64_t> live_count{0};

        // /proc/self/status VmRSS reader (kB), used for the whole-DB RSS delta.
        auto proc_kb = [](const char* field) -> uint64_t {
            axiom::storage::ifstream st("/proc/self/status");
            std::string line;
            const std::string field_key = std::string(field) + ":";
            while (std::getline(st, line)) {
                if (line.rfind(field_key, 0) == 0) {
                    uint64_t v = 0; for (char c : line) if (c >= '0' && c <= '9') v = v * 10 + (c - '0');
                    return v;  // kB
                }
            }
            return 0;
        };
        // /proc/self/smaps_rollup: splits resident memory into Anonymous (heap:
        // malloc'd structures — TRLMap, memtable, allocator slack — real,
        // non-reclaimable) vs the remainder (file-backed = mmap'd SST pages, which
        // the kernel reclaims under pressure). This separates real footprint from
        // filesystem-style cache. Both fields are in kB.
        auto proc_smaps = [](uint64_t& rss_kb, uint64_t& anon_kb) {
            axiom::storage::ifstream st("/proc/self/smaps_rollup");
            std::string line; rss_kb = 0; anon_kb = 0;
            while (std::getline(st, line)) {
                if (line.rfind("Rss:", 0) == 0) { uint64_t v=0; for (char c:line) if (c>='0'&&c<='9') v=v*10+(c-'0'); rss_kb=v; }
                else if (line.rfind("Anonymous:", 0) == 0) { uint64_t v=0; for (char c:line) if (c>='0'&&c<='9') v=v*10+(c-'0'); anon_kb=v; }
            }
        };

        // Pre-generate every key the selected workload can address up front.  A
        // fixed-keyspace churn performs overwrites only, so its addressable set is
        // exactly the load set; allocating another churn_ops keys there inflated
        // the supposedly-cancelled benchmark baseline in direct proportion to the
        // requested measurement duration (especially pathological for equal
        // load/churn runs).  Growing churn still needs the conservative
        // load+churn upper bound so it can index a new key on every operation.
        // This keeps the whole required key store allocated and RESIDENT before the
        // RSS baseline. The workload below only INDEXES into this vector, never
        // RSS baseline. The workload below only INDEXES into this vector, never
        // grows it, so the key store is byte-for-byte identical at both RSS
        // snapshots and cancels exactly in the delta — no estimate. Writing the
        // bytes (not just reserve()) is what faults the pages in. Keys use a
        // dedicated RNG so the value/decision stream on the main rng keeps its
        // distribution.
        {
            std::mt19937_64 keyrng(seed ^ 0x9E3779B97F4A7C15ULL);
            keys.klen = (size_t)key_len;
            const uint64_t addressable_keys = fixed_keyspace
                ? static_cast<uint64_t>(load_n)
                : static_cast<uint64_t>(load_n) + static_cast<uint64_t>(churn_ops);
            keys.arena.resize(static_cast<size_t>(addressable_keys) * keys.klen);
            // Same make_key, same dedicated RNG, same draw count per key: the
            // arena holds byte-identical keys to the vector-of-vectors store,
            // so every prior run at every scale remains comparable.
            for (size_t j = 0; j < keys.size(); j++) {
                const auto k = make_key((uint64_t)j, keyrng);
                std::memcpy(keys.arena.data() + j * keys.klen, k.data(), keys.klen);
            }
        }
        const uint64_t rss0_kb = proc_kb("VmRSS");
        uint64_t rss0_smaps = 0, anon0_kb = 0; proc_smaps(rss0_smaps, anon0_kb);
        std::cout << "  pre-generated " << keys.size() << " keys; RSS baseline "
                  << (rss0_kb / 1048576.0) << " GB (empty DB + full key store), anon "
                  << (anon0_kb / 1048576.0) << " GB" << std::endl;

        auto t0 = std::chrono::steady_clock::now();
        auto elapsed = [&]() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count() / 1000.0;
        };
        // Load phase, optionally multi-writer (--load-threads N): writers
        // stripe the pre-generated keys (all distinct, so interleaving is
        // arbitrary); each has its own value RNG (the shared mt19937 is not
        // thread-safe). Thread 0 prints the heartbeat off a shared counter so
        // a large load is never a silent black box.
        {
            std::atomic<int64_t> load_done_ctr{0};
            const int lt = std::max(1, load_threads);
            std::vector<std::thread> loaders;
            for (int t = 0; t < lt; t++) {
                loaders.emplace_back([&, t]() {
                    pthread_setname_np(pthread_self(), "axiom-load");
                    std::mt19937_64 vrng(seed * 6364136223846793005ULL + 1442695040888963407ULL + t);
                    int64_t last_i = 0;
                    double last_t = 0.0;
                    for (int64_t i = t; i < load_n; i += lt) {
                        do_put(keys[(size_t)i], vrng);
                        const int64_t done = load_done_ctr.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (t == 0 && done - last_i >= 2000000) {
                            const double now = elapsed();
                            const double rate = now > last_t ? (double)(done - last_i) / (now - last_t) : 0.0;
                            std::cout << "  [" << now << " s] loaded " << done << "/" << load_n
                                      << " (" << (uint64_t)rate << " puts/s)" << std::endl;
                            last_i = done; last_t = now;
                        }
                    }
                });
            }
            for (auto& th : loaders) th.join();
        }
        live_count.store((uint64_t)load_n, std::memory_order_release);
        std::cout << "  [" << elapsed() << " s] load done (" << load_n << " keys, "
                  << std::max(1, load_threads) << " writer(s), avg "
                  << (uint64_t)(elapsed() > 0 ? (double)load_n / elapsed() : 0.0)
                  << " puts/s)" << std::endl;

        // ── --hunt-routes: fast route-loss detector ─────────────────────
        // Every loaded key MUST have >= 1 TRLMap candidate. This is the exact
        // invariant the load-phase loss violates, it needs no disk I/O, and it
        // runs in seconds instead of the 230s Get sweep -- so attempts per hour
        // go up ~8x while the load shape that reproduces stays identical.
        // MAPSCAN prints the home chunk/slot per level for each victim, which
        // separates a destroyed entry from a misplaced one.
        if (hunt_routes) {
            db.ForceFlush();
            int hstable = 0, hwaited = 0;
            while (hstable < 5 && hwaited < 6000) {
                if (db.GetFlushQueueSize() == 0 && db.CompactionQuiescent() &&
                    db.GetTRLMap()->GovernorSettled()) hstable++;
                else hstable = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (++hwaited % 100 == 0)
                    std::cout << "  [" << elapsed() << " s] hunt draining: stable="
                              << hstable << "/5 " << db.CompactionStateString() << std::endl;
            }
            auto* trl = db.GetTRLMap();
            size_t no_route = 0;
            for (size_t i = 0; i < (size_t)load_n; i++) {
                const uint64_t h = trl->HashOfKey(keys[i].data(), keys[i].size());
                if (trl->GetByHash(h).empty()) {
                    if (++no_route <= 20) {
                        std::cout << "  ROUTELOSS idx " << i << " hash " << h << ":"
                                  << trl->DebugScanChunkForHash(h) << std::endl;
                    }
                }
            }
            std::cout << "  [" << elapsed() << " s] HUNT routes: " << load_n
                      << " keys, " << no_route << " with NO route" << std::endl;

            // 15 consecutive clean route sweeps (300M keys) against a ~20%
            // per-run failure rate is a 3.5% coincidence -- so route EXISTENCE
            // is not the broken invariant. The sweep that actually caught
            // gb10/gb11/gb14 is a real Get, which additionally fails when the
            // route names the wrong bucket or the probe misses inside the right
            // one. Run it here (8 threads, ~230s) and, for every victim, report
            // BOTH signals: whether the map had a route, and what MAPSCAN finds
            // at its home slot. One hit then settles destroyed vs misplaced vs
            // wrong-bucket without another round trip.
            std::atomic<uint64_t> get_missing{0};
            std::mutex vic_mu;
            std::vector<size_t> victims;
            {
                const int gt = std::max(1, get_threads);
                std::vector<std::thread> gs;
                for (int t = 0; t < gt; t++) {
                    gs.emplace_back([&, t]() {
                        std::vector<uint8_t> g;
                        for (size_t i = (size_t)t; i < (size_t)load_n; i += (size_t)gt) {
                            std::error_code e;
                            if (!db.Get(keys[i].data(), keys[i].size(), g, e)) {
                                get_missing.fetch_add(1, std::memory_order_relaxed);
                                std::lock_guard<std::mutex> lk(vic_mu);
                                if (victims.size() < 20) victims.push_back(i);
                            }
                        }
                    });
                }
                for (auto& th : gs) th.join();
            }
            std::cout << "  [" << elapsed() << " s] HUNT gets: " << load_n
                      << " keys, " << get_missing.load() << " NOT FOUND" << std::endl;
            for (size_t i : victims) {
                const uint64_t h = trl->HashOfKey(keys[i].data(), keys[i].size());
                auto cands = trl->GetByHash(h);
                std::ostringstream cs;
                for (uint16_t v : cands) cs << " " << v;
                std::cout << "  VICTIM idx " << i << " hash " << h
                          << " route_candidates[" << cands.size() << "]:" << cs.str()
                          << " |" << trl->DebugScanChunkForHash(h) << std::endl;
            }
            const bool hit = (no_route != 0) || (get_missing.load() != 0);
            std::cout << (hit ? "HUNT HIT" : "HUNT CLEAN") << std::endl;
            return hit ? 1 : 0;
        }

        // Post-load localization sweep: drain to quiescence, then verify every
        // loaded key is routable BEFORE any reader/churn concurrency. If keys are
        // already missing here, the corruption is in the load-phase migrations
        // (put-vs-migrate), not the read path. Single-threaded, no readers.
        {
            db.ForceFlush();
            int stable = 0, waited = 0;
            while (stable < 5 && waited < 6000) {  // cap ~600s: allow real 100M compaction to finish
                const size_t fq = db.GetFlushQueueSize();
                const bool cq = db.CompactionQuiescent();
                const bool gs = db.GetTRLMap()->GovernorSettled();
                // Quiescence = compaction done AND governor at target: freezing a
                // half-converged layout (e.g. narrow fired, la repack pending)
                // strands index bits and corrupts the measurement.
                if (fq == 0 && cq && gs) stable++;
                else stable = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                waited++;
                if (waited % 100 == 0) {
                    // Visible progress, not just state: SST count + on-disk MB
                    // change every merge wave, so the wait is never a static line.
                    uint64_t ssts = 0, mb = 0;
                    for (const auto& e : axiom::storage::fs::directory_iterator(data_dir)) {
                        std::error_code ec2;
                        if (!e.is_regular_file(ec2)) continue;
                        mb += e.file_size(ec2) >> 20;
                        if (e.path().extension() == ".sst") ssts++;
                    }
                    std::cout << "  [" << elapsed() << " s] post-load draining: flushq=" << fq
                              << " compaction=" << (cq ? "quiescent" : "busy")
                              << " governor=" << (gs ? "settled" : "pending")
                              << " stable=" << stable << "/5"
                              << " ssts=" << ssts << " diskMB=" << mb
                              << " " << db.CompactionStateString()
                              << " | " << db.WriteStallDiagString()
                              << "| " << db.GetTRLMap()->DrainDiagString() << std::endl;
                }
            }
            std::cout << "  [" << elapsed() << " s] post-load drain "
                      << (stable >= 5 ? "quiesced" : "TIMED OUT (thrashing)") << std::endl;
            if (!skip_verify) {
            // Read-amp scoped to THIS sweep. The whole-run aggregate mixes
            // populations -- memtable-served Gets that read nothing and millions
            // of negative probes that touch ~0.1 buckets each both drag it down,
            // so it cannot answer "what does a positive lookup cost". This sweep
            // is 100% positive keys against a freshly loaded, just-drained DB.
            const auto rs_pl0 = db.GetReadStats();
            std::atomic<uint64_t> pl_missing{0};
            std::atomic<uint64_t> pl_swept{0};
            {
                std::lock_guard<std::mutex> fl(g_missing_keys_mu);
                g_missing_keys.clear();
            }
            const int gt = std::max(1, get_threads);
            std::vector<std::thread> pls;
            for (int t = 0; t < gt; t++) {
                pls.emplace_back([&, t]() {
                    // NAMED so per-class CPU attribution has no anonymous bucket. These
                    // were unnamed, so a perf profile of the post-load sweep put 97% of
                    // samples in the process-name bucket and --comms=axiom-get returned
                    // NOTHING -- the same trap that hid the negative probers' 1.38 cores.
                    pthread_setname_np(pthread_self(), "axiom-plsweep");
                    std::vector<uint8_t> g;
                    uint64_t local = 0;
                    for (size_t i = (size_t)t; i < (size_t)load_n; i += (size_t)gt) {
                        std::error_code e;
                        if (!db.Get(keys[i].data(), keys[i].size(), g, e)) {
                            pl_missing.fetch_add(1, std::memory_order_relaxed);
                            std::lock_guard<std::mutex> fl(g_missing_keys_mu);
                            if (g_missing_keys.size() < 64)
                                g_missing_keys.emplace_back(i, std::string(
                                    reinterpret_cast<const char*>(keys[i].data()), keys[i].size()));
                        }
                        if (++local >= (1u << 18)) {
                            uint64_t s = pl_swept.fetch_add(local, std::memory_order_relaxed) + local;
                            local = 0;
                            if (t == 0)
                                std::cout << "  [" << elapsed() << " s] post-load sweep "
                                          << s << "/" << load_n << " ("
                                          << (100.0 * (double)s / (double)load_n) << "%), missing "
                                          << pl_missing.load(std::memory_order_relaxed) << std::endl;
                        }
                    }
                    pl_swept.fetch_add(local, std::memory_order_relaxed);
                });
            }
            {
                // Per-second read metrics for THIS phase. The churn reporter does not
                // start until later, so without this the post-load sweep emitted only
                // progress lines and its read path was unmeasurable.
                axiom::SweepReporter sr(db, "post-load", gt);
                for (auto& th : pls) th.join();
            }
            std::cout << "  [" << elapsed() << " s] POST-LOAD sweep: " << load_n
                      << " keys, missing " << pl_missing.load()
                      << (pl_missing.load() ? "  <-- corruption is in LOAD-phase migrations" : "  (load clean)")
                      << std::endl;
            // TRANSIENT vs PERMANENT. A key that misses in the sweep but is
            // found on immediate re-probe was never lost -- it was briefly
            // unroutable (read-inviolability breach during a migration).
            // Distinguishing the two decides which subsystem is at fault, and
            // the sweep counts alone cannot: gb10 missed 7 then 3, gb11 7 then
            // 2, i.e. most keys returned.
            {
                std::lock_guard<std::mutex> fl(g_missing_keys_mu);
                if (!g_missing_keys.empty()) {
                    size_t back = 0;
                    std::vector<uint8_t> rg;
                    for (auto& mk : g_missing_keys) {
                        std::error_code re;
                        if (db.Get(reinterpret_cast<const uint8_t*>(mk.second.data()),
                                   mk.second.size(), rg, re))
                            ++back;
                    }
                    for (auto& mk : g_missing_keys) {
                        const uint64_t h = db.GetTRLMap()->HashOfKey(
                            reinterpret_cast<const uint8_t*>(mk.second.data()),
                            mk.second.size());
                        std::cout << "  MAPSCAN idx " << mk.first
                                  << " hash " << h << ":"
                                  << db.GetTRLMap()->DebugScanChunkForHash(h) << std::endl;
                    }
                    std::cout << "  ZEROCAND post-load: "
                              << db.GetReadStats().zero_cand_reappear
                              << " reads got no candidates then candidates on re-ask"
                              << std::endl;
                    std::cout << "  REPROBE post-load: " << back << "/"
                              << g_missing_keys.size()
                              << " missing keys now FOUND ("
                              << (back == g_missing_keys.size()
                                      ? "all TRANSIENT: read-path/migration visibility"
                                      : "some PERMANENT: real route/data loss")
                              << ")" << std::endl;
                }
            }
            {
                const auto rs_pl1 = db.GetReadStats();
                const double dg = double(rs_pl1.gets - rs_pl0.gets);
                if (dg > 0) {
                    const double dpr = double(rs_pl1.page_reads - rs_pl0.page_reads);
                    const double dpb = double(rs_pl1.bucket_probes - rs_pl0.bucket_probes);
                    const double dpm = double(rs_pl1.probe_misses - rs_pl0.probe_misses);
                    std::cout << "  POST-LOAD read-amp (positive keys only): "
                              << (dpr / dg) << " page reads/get, "
                              << (dpb / dg) << " probes/get, "
                              << (dpm / dg) << " WASTED reads/get, "
                              << ((dpr - dpb) / dg) << " extra pages/get in-bucket"
                              << "  [gets=" << (uint64_t)dg << " reads=" << (uint64_t)dpr
                              << " probes=" << (uint64_t)dpb << " wasted=" << (uint64_t)dpm
                              << "]" << std::endl;
                }
            }
            }
        }

        std::atomic<bool> stop_readers{false};
        // Drain-time reader throttle: full-tilt readers during the final drain
        // pin the device at its IOPS ceiling (measured 93-97k reads/s) and
        // starve merge input reads — drains rode their 600s cap at ~4MB/s of
        // compaction output, stretching the regen-debt window whose width-0
        // values then multiply wasted probes (0.08 -> 6.46/get), which adds
        // more IOPS: a self-reinforcing stall. Throttled (~1k gets/s total)
        // the drain-visibility safety net stays (misses during merges are
        // still caught) at ~1% of the IOPS cost.
        std::atomic<bool> drain_throttle{false};
        // Per-thread latency histograms (P7). read_ns below stays for the running mean
        // in the periodic reporter; these carry the tail, which is where stalls live.
        HistogramRegistry get_lat_hist, put_lat_hist;
        std::atomic<uint64_t> reads{0}, read_miss{0};
        std::atomic<uint64_t> read_ns{0};
        std::vector<std::thread> readers;
        for (int t = 0; t < get_threads; t++) {
            readers.emplace_back([&, t]() {
                // Named so runqueue wait can be attributed to READERS specifically via
                // /proc/self/task/<tid>/schedstat. The question that needs it: 8 reader
                // threads reach only 46,600 preads/s while the device does ~98,800 at
                // the same nominal depth, and it takes 32 threads to reach 91,400.
                // If a reader's measured pread duration includes time waiting to be
                // SCHEDULED after the IO completed, then real device depth is ~3.8 not
                // the 7.6 our Little's-law qd reports, which is exactly why 8 threads
                // cannot saturate. ru_nivcsw could not see this: a thread blocked in
                // pread did not get preempted, it blocked voluntarily and then waited
                // for a CPU, which increments no involuntary-switch counter.
                pthread_setname_np(pthread_self(), "axiom-get");
                // AXIOM_READER_CPUS=N: give readers their OWN N cores, disjoint from
                // everything else. Attacks reader WAKE LATENCY, which is the largest
                // remaining read cost: ~37us of every Get is runqueue wait -- time
                // after the IO has already completed, spent waiting for a core.
                //
                // WHY PARTITION RATHER THAN SPIN. Polling for completion instead of
                // sleeping would remove the wake entirely, but device p50 is 68us, so
                // catching even half the completions costs ~70us of spin per read; at
                // 8 readers x ~8,600 reads/s that is ~4.8 CORES of spin on an 8-core box
                // already at 5.5-5.8. You would spend 70us of CPU to save 37us and
                // starve the writers. Same arithmetic kills io_uring IOPOLL here.
                //
                // WHY IT SHOULD WORK. The wait is not capacity -- system CPU peaks at
                // 81% with ~1.5 cores idle. It is BURSTINESS: 26.5% of 2ms samples had
                // 16+ threads runnable on 8 cores while 34% had 1-3. A woken reader
                // loses the race for a core during a burst. Reserving cores means the
                // burst cannot reach them: readers use only 1.5-1.8 cores of CPU, so a
                // 3-core reservation is ample and still leaves 5 for writers/flush/
                // compaction, which together use ~3.
                //
                // COST TO WATCH: readers are hard-capped at N cores, so if N is too
                // small this trades wake latency for a throughput ceiling.
                if (const char* rc = std::getenv("AXIOM_READER_CPUS")) {
                    const int ncpu = static_cast<int>(std::thread::hardware_concurrency());
                    int n = std::atoi(rc);
                    if (n > 0 && n < ncpu) {
                        cpu_set_t set;
                        CPU_ZERO(&set);
                        // Readers take the TOP n cores; writers/flush/compaction are
                        // confined to the rest below.
                        for (int c = ncpu - n; c < ncpu; ++c) CPU_SET(c, &set);
                        pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
                    }
                }
                std::mt19937_64 r(seed * 7919 + t);
                std::vector<uint8_t> got;
                LatencyHistogram* lat = get_lat_hist.NewThreadHistogram();
                while (!stop_readers.load(std::memory_order_relaxed)) {
                    if (drain_throttle.load(std::memory_order_relaxed))
                        std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    uint64_t n = live_count.load(std::memory_order_acquire);
                    if (n == 0) continue;
                    const auto& k = keys[r() % n];
                    std::error_code gerr;
                    auto s0 = std::chrono::steady_clock::now();
                    bool found = db.Get(k.data(), k.size(), got, gerr);
                    const uint64_t dt_ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - s0).count();
                    read_ns.fetch_add(dt_ns, std::memory_order_relaxed);
                    lat->Add(dt_ns);
                    reads.fetch_add(1, std::memory_order_relaxed);
                    if (!found) {
                        uint64_t mn = read_miss.fetch_add(1, std::memory_order_relaxed);
                        // Atomic-ish forensic pair at FIRST detection, before any
                        // retry sleeps: candidates and the raw chunk scan see the
                        // same chunk state (the post-ladder autopsy below runs
                        // seconds later, after merges may have reshaped things).
                        if (mn < 6) {
                            const uint64_t h0 =
                                db.GetTRLMap()->HashOfKey(k.data(), k.size());
                            std::ostringstream os0;
                            struct timespec ts_mn{};
                            clock_gettime(CLOCK_MONOTONIC, &ts_mn);
                            os0 << "  [miss-now] t=" << elapsed()
                                << " mono=" << (ts_mn.tv_sec + ts_mn.tv_nsec / 1e9)
                                << " hash=" << std::hex << h0
                                << std::dec << " cands=[";
                            for (uint16_t cv : db.GetTRLMap()->GetByHash(h0)) os0 << " " << cv;
                            // IMMEDIATE probe, BEFORE the retry ladder: the post-ladder
                            // probe runs ~1.1s late and has only ever seen the healed
                            // post-commit state. This one sees the metadata that failed.
                            os0 << " ] probe0{" << db.DebugProbeKey(k.data(), k.size())
                                << "} rawscan:" << db.GetTRLMap()->DebugScanChunkForHash(h0)
                                << std::endl;
                            std::cerr << os0.str();
                        }
                        if (mn < 30) {
                            uint64_t idx = 0;
                            for (size_t j = k.size() - 8; j < k.size(); j++) idx = (idx << 8) | k[j];
                            std::ostringstream os;
                            os << "  [miss] t=" << elapsed() << " idx=" << idx
                               << " quiescent=" << db.CompactionQuiescent() << " cands=[";
                            for (uint16_t cv : db.GetTRLMap()->Get(k.data(), k.size())) os << " " << cv;
                            os << " ]";
                            if (mn < 30) {
                                const uint64_t h =
                                    db.GetTRLMap()->HashOfKey(k.data(), k.size());
                                os << " hash=" << std::hex << h << std::dec
                                   << " flips=[";
                                // Probe single-bit-flipped hashes: a hit means the
                                // entry EXISTS but is mis-addressed; the bit position
                                // names the transition that mis-filed it.
                                for (int fb = 0; fb < 32; fb++) {
                                    auto fc = db.GetTRLMap()->GetByHash(h ^ (1ULL << (63 - fb)));
                                    if (!fc.empty()) {
                                        os << " b" << fb << ":(";
                                        for (uint16_t v2 : fc) os << " " << v2;
                                        os << " )";
                                    }
                                }
                                os << " ] probe{"
                                   << db.DebugProbeKey(k.data(), k.size()) << "}";
                                os << " rawscan:" << db.GetTRLMap()->DebugScanChunkForHash(h);
                            }
                            os << std::endl;
                            std::cerr << os.str();
                        }
                    }
                }
            });
        }

        // Negative probers: keys guaranteed absent (counter suffix disjoint from
        // every inserted key). Run CONCURRENTLY with the churn writers, so the
        // measurement sees the "many resident runs / new L0 constantly created"
        // condition, not a quiesced best case. routing-FP = a negative key that
        // gets >= 1 spurious TRLMap candidate (the wasted-I/O event, comparable
        // to a RocksDB per-SST bloom false positive); system-FP = db.Get wrongly
        // reports present (must stay 0 — the on-disk probe rejects it).
        const uint64_t kNegBase =
            static_cast<uint64_t>(load_n) + static_cast<uint64_t>(churn_ops) + 1000ULL;
        std::atomic<uint64_t> neg_total{0}, neg_routing_fp{0}, neg_cand_sum{0}, neg_system_fp{0};
        const int neg_threads = 2;
        // PACED. Unthrottled, these two probers issued ~70,700 Get/s -- MORE than the
        // 8-thread reader pool being measured (~58,000 r/s) -- and burned 1.02 cores
        // (0.507 + 0.513, measured via /proc/self/task schedstat, identified by gdb
        // backtrace to this lambda). That CPU is taken from the reader threads and shows
        // up as reader runqueue wait, which is the read-side bottleneck
        // (project_axiom_reader_runqueue: reader wait tracks total CPU volume). Their
        // device reads also land in IoAccount::kGetRead, inflating get-rd relative to
        // r/s. So the instrument was distorting both axes it exists to inform.
        //
        // The precision was never needed. For a binomial estimate of a ~3.3% FPR at
        // +/-0.1% absolute (95% CI): n >= p(1-p)(1.96/0.001)^2 ~= 124,000 samples.
        // 3.5M probes is ~28x that. 2,000/s total over a 50s churn yields ~100,000
        // probes = +/-0.11%, indistinguishable for our purposes at ~1/35th the CPU.
        //
        // Paced against a CUMULATIVE schedule so the ~53us sleep_for granularity cannot
        // eat the rate (overshoot is absorbed at the next iteration rather than
        // compounding -- the mistake that cost the write pacer 90% of its target).
        double neg_rate_total = 2000.0;
        if (const char* e = std::getenv("AXIOM_NEG_PROBE_RATE")) {
            const double v = std::atof(e);
            if (v >= 0.0) neg_rate_total = v;   // 0 = unpaced (old behaviour)
        }
        const double neg_rate_per_thread =
            neg_rate_total > 0.0 ? neg_rate_total / neg_threads : 0.0;
        // ─── ORDERED-WRITE VERIFIER: catches STALE READS under real load ───────
        //
        // WHY THIS EXISTS. The churn readers check only `found`, never the value, so
        // a Get that returns a correct-but-OLD value is invisible to them. That is
        // exactly how the 2026-07-31 stale-read bug survived: Database::Get resolved
        // same-key duplicates across a set's memtables by SHARD INDEX rather than
        // sequence number, and MemtableSet::SelectMemtable assigns shards per WRITER
        // THREAD, so two threads updating one key left two versions and the older one
        // won whenever it sat in a higher-numbered shard. 64/64 deterministic, and
        // every sweep and FORENSIC check passed throughout, because presence-only
        // verification cannot see it.
        //
        // WHY NOT A PER-KEY STAMP ON THE CHURN KEYS. With several churn writers
        // racing one key, the database legitimately holds whichever Put COMPLETED
        // last, which is not necessarily the highest stamp -- so "returned stamp >=
        // highest committed stamp" produces false positives. The check needs a
        // known-order pair of writes, which needs exclusive ownership of the key.
        //
        // DESIGN. Two threads share a PRIVATE key range that no churn writer touches.
        // Per round they write the same key in a barrier-enforced order (A then B),
        // then assert the read sees B's value. Runs CONCURRENTLY with churn so it
        // exercises real rotation/flush/merge states rather than a quiesced case.
        // PACED (default 500 rounds/s, AXIOM_ORDER_PROBE_RATE=0 disables): an
        // unthrottled probe is how the FPR prober came to burn 1.02 cores and distort
        // the very read metrics it informed.
        // DEFAULT OFF. I added this verifier, defaulted it ON, and it cost ~65% of
        // write throughput (w/s 1,422,363 before it existed vs ~500,000 with it) while
        // tripling churn wall. It also never demonstrated catching the bug it was built
        // for. A benchmark addition must be off until its cost is bounded AND its
        // detection power is proven; this had neither. AXIOM_ORDER_PROBE_RATE=500 to
        // enable. The proven guard for the stale-read invariant is
        // --test-memtable-order, which is deterministic and costs under a second.
        double order_rate = 0.0;
        if (const char* e = std::getenv("AXIOM_ORDER_PROBE_RATE")) {
            const double v = std::atof(e);
            if (v >= 0.0) order_rate = v;
        }
        std::atomic<uint64_t> order_rounds{0}, order_stale{0}, order_missing{0};
        std::vector<std::thread> orderprobes;
        if (order_rate > 0.0) {
            // Private keyspace, disjoint from both the churn keys and the negative
            // probers' counter range.
            const uint64_t kOrderBase =
                static_cast<uint64_t>(load_n) + static_cast<uint64_t>(churn_ops) + 500000000ULL;
            // ONE atomic carries BOTH the round and the step: state = round*2 + step,
            // step 0 = awaiting the first write, 1 = awaiting the second. Deriving the
            // role from two separate atomics raced -- a thread could read the new round
            // with the old step, both threads would conclude they write first, and the
            // pair would stall (observed: 26 rounds completed instead of ~3000).
            // Every decision below comes from a SINGLE read, and every transition is a
            // CAS, so the two threads cannot disagree about whose turn it is.
            static std::atomic<uint64_t> order_state{0};
            const auto probe_t0 = std::chrono::steady_clock::now();
            // EIGHT threads, not two, and each round picks an ordered PAIR from the
            // round number so all 56 (first,second) combinations get exercised. With
            // only two probe threads their home shards are fixed for the whole run, so
            // if that single pair collides on one shard -- or sits in the order that
            // reverse-index resolution happens to get right -- no round is ever
            // bug-triggering. Measured: 6,469 rounds with the bug RESTORED produced
            // zero detections. Cycling pairs is what makes the verifier able to fail.
            const int kOrderThreads = 8;
            for (int t = 0; t < kOrderThreads; t++) {
                orderprobes.emplace_back([&, t]() {
                    pthread_setname_np(pthread_self(), "axiom-ordp");
                    std::mt19937_64 r(seed * 7919 + 5150 + t);
                    std::vector<uint8_t> got;
                    while (!stop_readers.load(std::memory_order_relaxed)) {
                        const uint64_t st = order_state.load(std::memory_order_acquire);
                        const uint64_t round = st >> 1;
                        const int step = static_cast<int>(st & 1ull);
                        // Alternate which thread writes first. NOT cosmetic: the stale
                        // read only manifests when the LATER write lands in a LOWER
                        // shard, and home shards are handed out in first-call order --
                        // so a fixed order would always put the later write in the
                        // higher shard and reverse-index resolution would look correct.
                        // A verifier that passes on buggy code is worse than none.
                        const int first_thread = static_cast<int>(round % 8ull);
                        int second_thread = static_cast<int>((round / 8ull) % 8ull);
                        if (second_thread == first_thread)
                            second_thread = (second_thread + 1) % 8;
                        const std::vector<uint8_t> k = make_key(kOrderBase + round, r);
                        if (step == 0) {
                            // SLEEP, DO NOT SPIN. With 8 probe threads and only 2 acting
                            // per round, 6 sat in yield() loops and burned ~2.3 CORES --
                            // measured as cores 7.78 against a ~5.5 baseline, which
                            // silently contaminated an A/B I was running at the time.
                            // This is the same defect as the unpaced FPR prober, and a
                            // harness that distorts the machine cannot measure it. At
                            // ~500 rounds/s a round is ~2ms, so 200us granularity costs
                            // nothing in throughput and ~0 CPU.
                            if (t != first_thread) {
                                std::this_thread::sleep_for(std::chrono::microseconds(200));
                                continue;
                            }
                            std::vector<uint8_t> val(48, 'A');   // the EARLIER write
                            db.Put(k.data(), k.size(), val.data(), val.size());
                            order_state.compare_exchange_strong(
                                const_cast<uint64_t&>(st), st + 1,
                                std::memory_order_acq_rel, std::memory_order_acquire);
                        } else {
                            if (t != second_thread) {
                                std::this_thread::sleep_for(std::chrono::microseconds(200));
                                continue;
                            }
                            std::vector<uint8_t> val(48, 'B');   // the LATER write: must win
                            db.Put(k.data(), k.size(), val.data(), val.size());
                            std::error_code ge;
                            if (!db.Get(k.data(), k.size(), got, ge)) {
                                order_missing.fetch_add(1, std::memory_order_relaxed);
                            } else if (got.empty() || got[0] != 'B') {
                                order_stale.fetch_add(1, std::memory_order_relaxed);
                            }
                            order_rounds.fetch_add(1, std::memory_order_relaxed);
                            uint64_t expect = st;
                            order_state.compare_exchange_strong(
                                expect, (round + 1) << 1,
                                std::memory_order_acq_rel, std::memory_order_acquire);
                            // PACE ON THE GLOBAL ROUND COUNT, NOT A PER-THREAD ONE.
                            // Charging the schedule to each thread's own `done` was
                            // wrong: with 8 threads cycling pairs, a thread closes only
                            // ~1/8 of rounds, so each paced ITSELF to order_rate and the
                            // aggregate came out ~8x over. Measured 213,534 rounds where
                            // 500/s x 126s = ~63,000 was intended (3.4x), and across
                            // smoke runs the rate wandered 341-3,876/s -- an
                            // uncontrolled-rate harness component, which is what made
                            // the A/B baseline irreproducible (w/s 964,993 vs 490,201 on
                            // identical configs three minutes apart).
                            // round+1 rounds have completed when we get here.
                            const double target_s = double(round + 1) / order_rate;
                            const double actual_s = std::chrono::duration<double>(
                                std::chrono::steady_clock::now() - probe_t0).count();
                            if (target_s > actual_s)
                                std::this_thread::sleep_for(
                                    std::chrono::duration<double>(target_s - actual_s));
                        }
                    }
                });
            }
        }

        std::vector<std::thread> negprobers;
        for (int t = 0; t < neg_threads; t++) {
            negprobers.emplace_back([&, t]() {
                pthread_setname_np(pthread_self(), "axiom-negp");
                std::mt19937_64 r(seed * 104729 + 17 + t);
                std::vector<uint8_t> got;
                uint64_t ctr = kNegBase + static_cast<uint64_t>(t) * 100000000ULL;
                const auto neg_t0 = std::chrono::steady_clock::now();
                uint64_t my_probes = 0;
                while (!stop_readers.load(std::memory_order_relaxed)) {
                    if (drain_throttle.load(std::memory_order_relaxed))
                        std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    if (neg_rate_per_thread > 0.0) {
                        const double target_s = double(my_probes) / neg_rate_per_thread;
                        const double actual_s = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - neg_t0).count();
                        if (target_s > actual_s)
                            std::this_thread::sleep_for(
                                std::chrono::duration<double>(target_s - actual_s));
                    }
                    ++my_probes;
                    const std::vector<uint8_t> k = make_key(ctr++, r);
                    auto cands = db.GetTRLMap()->Get(k.data(), k.size());
                    std::error_code gerr;
                    bool found = db.Get(k.data(), k.size(), got, gerr);
                    neg_total.fetch_add(1, std::memory_order_relaxed);
                    if (!cands.empty()) {
                        neg_routing_fp.fetch_add(1, std::memory_order_relaxed);
                        neg_cand_sum.fetch_add(cands.size(), std::memory_order_relaxed);
                    }
                    if (found) neg_system_fp.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        // Reporter
        std::atomic<uint64_t> writes{0};
        std::atomic<bool> stop_reporter{false};
        std::thread reporter([&]() {
            pthread_setname_np(pthread_self(), "axiom-report");
            uint64_t last_r = 0, last_w = 0, last_rns = 0;
            auto rs_prev = db.GetReadStats();
            auto io_prev = axiom::IoAccount::Instance().Snapshot();
            auto cq_prev = axiom::IoAccount::Instance().HistSnapshot();
            // Runqueue wait of the READER threads. schedstat field 2 is nanoseconds
            // spent runnable-but-not-running. This is the counter ru_nivcsw could not
            // provide: a thread that blocked in pread and then waits for a CPU after
            // the IO completes records NO involuntary context switch, yet that wait
            // lands inside the pread duration we measure -- inflating it and making
            // our Little's-law qd overstate real device depth.
            // Walks /proc/self/task once per window; only threads named axiom-get.
            // PER-CLASS CPU time AND runqueue wait, from /proc/self/task/<tid>/
            // schedstat: field 1 = ns on CPU, field 2 = ns runnable-but-not-running.
            //
            // WHY BOTH, AND WHY PER CLASS. Readers accumulate 2.6-3.6 thread-equivalents
            // of runqueue wait while the process uses only 5.83 of 8 cores -- 2.17 cores
            // apparently idle. Ruled out already: cgroup quota (none), cpuset (all 8),
            // hypervisor steal (0.02%), IRQ funnelling (8 hw queues, one IRQ per CPU),
            // and the IO scheduler (rq wait identical under kyber/none/mq-deadline).
            // So the contention is in-guest and between OUR OWN threads -- but "cores
            // busy" cannot say WHICH threads burn the CPU and WHICH pay the wait. This
            // can: cpu and rq side by side, bucketed by thread name, with the count of
            // threads per class. loadavg reports 223 tasks system-wide, so the
            // assumption of ~28 threads also needs checking rather than asserting.
            // PER-THREAD CPU time AND runqueue wait, from /proc/self/task/<tid>/
            // schedstat: field 1 = ns on CPU, field 2 = ns runnable-but-not-running.
            //
            // KEYED BY TID, NOT BY NAME. The first version of this bucketed by thread
            // name and differenced the buckets, which is wrong because the thread set
            // changes: flush threads appeared (n 8 -> 9 -> 10) so a new thread's whole
            // cumulative counter was charged as one window's delta, and an exiting
            // compaction thread made a bucket go backwards into unsigned wraparound
            // (cpu18446744072.23). The tell was arithmetic: summed classes gave 6.64
            // thread-equivalents of CPU (matching cores=6.62) but 7.64 of runqueue wait,
            // which is impossible -- a thread can only wait while every core is busy.
            // So: diff per TID, and only for TIDs present in BOTH samples. Threads that
            // appear or vanish mid-window contribute nothing rather than garbage, and
            // the arrival/departure count is reported so that is visible too.
            //
            // WHY BOTH COLUMNS. cpu says who burns the cores; rq says who pays for it.
            // A class with low cpu and high rq is a victim, not a cause. Already ruled
            // out as causes of the readers' wait: cgroup quota (none), cpuset (all 8),
            // hypervisor steal (0.02%), IRQ funnelling (8 hw queues, 1 IRQ per CPU),
            // and the IO scheduler (rq identical under kyber/none/mq-deadline).
            struct ThreadSched { unsigned long long cpu_ns, rq_ns; std::string name; };
            auto sched_by_tid = []() {
                std::map<int, ThreadSched> out;
                DIR* d = opendir("/proc/self/task");
                if (d == nullptr) return out;
                while (struct dirent* e = readdir(d)) {
                    if (e->d_name[0] == '.') continue;
                    const int tid = std::atoi(e->d_name);
                    if (tid <= 0) continue;
                    char path[256];
                    std::snprintf(path, sizeof(path), "/proc/self/task/%d/schedstat", tid);
                    FILE* f = std::fopen(path, "r");
                    if (f == nullptr) continue;
                    unsigned long long cpu_ns = 0, rq_ns = 0, slices = 0;
                    const int got = std::fscanf(f, "%llu %llu %llu", &cpu_ns, &rq_ns, &slices);
                    std::fclose(f);
                    if (got != 3) continue;
                    std::snprintf(path, sizeof(path), "/proc/self/task/%d/comm", tid);
                    f = std::fopen(path, "r");
                    char comm[64] = {0};
                    if (f != nullptr) {
                        if (std::fgets(comm, sizeof(comm), f) != nullptr)
                            for (char* c = comm; *c; ++c) if (*c == '\n') { *c = 0; break; }
                        std::fclose(f);
                    }
                    out[tid] = ThreadSched{cpu_ns, rq_ns, std::string(comm)};
                }
                closedir(d);
                return out;
            };
            auto sched_prev = sched_by_tid();
            auto reader_rq_ns = [&sched_by_tid]() -> unsigned long long {
                unsigned long long total = 0;
                for (const auto& kv : sched_by_tid())
                    if (kv.second.name.compare(0, 9, "axiom-get") == 0) total += kv.second.rq_ns;
                return total;
            };
            unsigned long long rq_prev = reader_rq_ns();
            double cpu_prev_s = axiom::CpuAccount::ProcCpuSeconds();
            auto cpu_prev_tp = std::chrono::steady_clock::now();
            uint64_t cpu_prev_cls[axiom::CpuAccount::kNumCpuClasses] = {0};
            uint64_t wall_prev_cls[axiom::CpuAccount::kNumCpuClasses] = {0};
            // GET SEGMENTS PER WINDOW. The cumulative figures printed at exit are
            // useless for churn: they sample ~45M Gets of which only ~2M are the
            // churn readers -- the other ~43M are the post-load and at-rest
            // verification sweeps, which run with NO concurrent writers. So the
            // cumulative mean (86.4us, 86% of it pread) describes an idle device
            // and says nothing about why a churn-window read costs 184-341us.
            // Differencing per window fixes the population.
            // SIZED FROM THE ENUM, not a literal. These were [4] while the reporting
            // loop below iterates 5 segments (kGetMem was appended), so index 4 read
            // AND WROTE one past the end -- a stack overrun that underflowed mem's
            // count to 18446744045315002684 and corrupted the adjacent deltas too.
            static_assert(axiom::Database::kGetSegPublicCount == 7,
                          "gseg arrays must match the GetSeg enum");
            uint64_t gs_prev_n[axiom::Database::kGetSegPublicCount] = {0};
            uint64_t gs_prev_ns[axiom::Database::kGetSegPublicCount] = {0};
            for (int i = 0; i < axiom::Database::kGetSegPublicCount; i++) {
                auto g = db.GetSegment(i);
                gs_prev_n[i] = g.count; gs_prev_ns[i] = g.total_ns;
            }
            auto lk_prev = axiom::Memtable::GetLockStats();
            auto st_prev = db.GetStallTotals();
            uint64_t lk_prev_wait = axiom::Memtable::GetLockStats().ex_wait_ns;
            uint64_t neg_prev_total = neg_total.load(std::memory_order_relaxed);
            uint64_t neg_prev_fp = neg_routing_fp.load(std::memory_order_relaxed);
            uint64_t neg_prev_cands = neg_cand_sum.load(std::memory_order_relaxed);
            while (!stop_reporter.load()) {
                for (int i = 0; i < report_s * 10 && !stop_reporter.load(); i++)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (stop_reporter.load()) break;
                uint64_t r = reads.load(), w = writes.load(), rns = read_ns.load();
                auto rs = db.GetReadStats();
                double dr = double(r - last_r), dw = double(w - last_w);
                double lat_us = dr > 0 ? double(rns - last_rns) / dr / 1000.0 : 0;
                const uint64_t neg_now_total = neg_total.load(std::memory_order_relaxed);
                const uint64_t neg_now_fp = neg_routing_fp.load(std::memory_order_relaxed);
                const uint64_t neg_now_cands = neg_cand_sum.load(std::memory_order_relaxed);
                const uint64_t neg_dn = neg_now_total - neg_prev_total;
                const uint64_t neg_dfp = neg_now_fp - neg_prev_fp;
                const uint64_t neg_dc = neg_now_cands - neg_prev_cands;
                // DENOMINATOR = ALL db.Get calls this interval (rs.gets), NOT the
                // churn readers' counter. The probe-miss numerators are db-wide,
                // and the negative probers run an unthrottled loop whose every
                // spurious candidate burns a real probe -- dividing by reader
                // gets alone charged their misses to a population that never
                // made them and reported 0.17 wasted probes/get where the true
                // rates were 0.02 (positive) / 0.085 (negative). Same error
                // class as dividing two independently sampled rates.
                double dg = double(rs.gets - rs_prev.gets);
                double miss_rate = dg > 0 ? double(rs.probe_misses - rs_prev.probe_misses) / dg : 0;
                // Wasted probes SPLIT BY CAUSE, per Get, over this interval. fp is the only
                // component the collision model predicts (n/2^K); stale is sweep latency;
                // reprobe is the retry ladder. Whichever dominates names the fix, and none
                // of them should grow with run count -- the map is a maplet, not a filter.
                std::ostringstream probes;
                if (dg > 0) {
                    probes << " fp=" << std::fixed << std::setprecision(4)
                           << double(rs.probe_fp - rs_prev.probe_fp) / dg
                           << " stale=" << double(rs.probe_stale - rs_prev.probe_stale) / dg
                           << " reprobe=" << double(rs.probe_reprobe - rs_prev.probe_reprobe) / dg;
                    // fp by tier, per Get over this interval -- the measured side
                    // of the per-level fcN prediction on the same line. Only
                    // tiers that burned probes are printed.
                    probes << " fpT=[";
                    bool first_t = true;
                    for (size_t t = 0; t < rs.probe_fp_tier.size(); ++t) {
                        const uint64_t d = rs.probe_fp_tier[t] - rs_prev.probe_fp_tier[t];
                        if (!d) continue;
                        if (!first_t) probes << " ";
                        first_t = false;
                        probes << "t" << t << ":" << std::setprecision(4) << double(d) / dg;
                    }
                    probes << "]";
                }
                // Full level diag rather than the old bsp+wmin..wmax compact form:
                // it carries n / fc / keff / FC_TOTAL, so the PREDICTED wasted
                // probes sit on the same line as the MEASURED wasted-probes/get.
                // Reading them together is the only way to tell "the filter is
                // sized wrong" from "something else is burning probes".
                // Per-window Get attribution: resolve / fd-pin / pread / total, over
                // THIS window's reads only. "unatt" is total minus the three parts,
                // each normalised by the TOTAL count so partial-population segments
                // (a memtable hit performs no pread) cannot inflate the sum.
                std::ostringstream gseg;
                {
                    // COUNTS ARE PRINTED, not just means: the segments cover
                    // DIFFERENT populations (a memtable hit performs no pread) and
                    // omitting the counts is what let me compare a 44.2us mean
                    // against a 166.0us harness latency and call it a finding.
                    static const char* gn[7] = {"res", "fd", "pread", "tot", "mem", "fqmx", "probe"};
                    uint64_t dn[7], dns[7];
                    for (int i = 0; i < 7; i++) {
                        auto g = db.GetSegment(i);
                        dn[i]  = g.count    - gs_prev_n[i];
                        dns[i] = g.total_ns - gs_prev_ns[i];
                        gs_prev_n[i] = g.count; gs_prev_ns[i] = g.total_ns;
                    }
                    if (dn[3]) {
                        gseg << " | gseg[";
                        // Per-segment MEAN over that segment's OWN count, so each
                        // figure is the real per-occurrence cost.
                        for (int i = 0; i < 7; i++)
                            gseg << (i ? " " : "") << gn[i] << "="
                                 << std::fixed << std::setprecision(1)
                                 << (dn[i] ? dns[i] / (double)dn[i] / 1000.0 : 0.0)
                                 << "us/" << dn[i];
                        // Residual against the whole call, normalised by the total
                        // count so the parts are commensurable with the whole.
                        const double t   = dns[3] / (double)dn[3] / 1000.0;
                        const double acc = (dns[4] + dns[0] + dns[1] + dns[2])
                                         / (double)dn[3] / 1000.0;
                        gseg << " unatt=" << std::setprecision(1) << (t - acc) << "us]"
                             << std::defaultfloat;
                    }
                }
                std::ostringstream widths;
                widths << gseg.str() << " | " << db.GetTRLMap()->DrainDiagString();
                // Tier run counts and inflight-merge count were only ever printed during
                // DRAINS, so compaction concurrency while writers are active -- the thing
                // that decides whether compaction can saturate the device alongside the
                // write path -- was invisible in exactly the phase that matters. Reuses
                // the existing diag string; once per report_s, so its filesystem::space()
                // call is irrelevant.
                // PER-CLASS DEVICE IO for this window. External iostat gives the
                // device total but cannot separate point lookups from merge input
                // and flush output, and that attribution is the whole question:
                // the good operating point (400 MiB/s read + 390 write at depth
                // ~40, 1-3ms) and the bad one (same reads, 287 write, depth 145,
                // 20-30ms) differ in how the classes share the queue, not in the
                // total. qd is Little's-law concurrency (busy/wall), so these are
                // directly comparable to iostat's aqu-sz, per class.
                std::ostringstream ioblk;
                {
                    const auto io_now = axiom::IoAccount::Instance().Snapshot();
                    ioblk << " | io[";
                    for (int ic = 0; ic < axiom::IoAccount::kNumClasses; ++ic) {
                        const auto k = static_cast<axiom::IoAccount::Class>(ic);
                        const auto rr = axiom::IoAccount::RateBetween(io_prev, io_now, k);
                        if (rr.ops_per_s < 1.0) continue;   // silent classes add noise
                        ioblk << " " << axiom::IoAccount::Name(k) << "="
                              << std::fixed << std::setprecision(0) << rr.mib_per_s << "MiB/s"
                              << "/qd" << std::setprecision(1) << rr.concurrency
                              << "/" << std::setprecision(0) << rr.avg_lat_us << "us";
                    }
                    ioblk << " ]" << std::defaultfloat;
                    io_prev = io_now;
                }
                // Foreground read latency AS A CURVE against compaction-read depth,
                // replacing the merge/non-merge time bins. Each bucket is "a Get
                // read was issued while N compaction reads were in flight"; the
                // classification happens at issue inside IoScope, so no window can
                // blend two regimes and no boundary alignment is needed. Emitted as
                // per-window deltas: count, mean us, max us.
                //
                // Read it as a slope. Bucket 0 is the uncontended cost, and the
                // spread from 0 to 8+ is exactly what a per-class admission gate
                // would be buying back.
                // Reader runqueue wait for this window, expressed two ways: as
                // thread-equivalents (how many readers' worth of time was spent
                // waiting for a CPU) and as microseconds per Get, which is directly
                // comparable to the gseg pread figure. If rq/get is a large fraction
                // of pread, then our measured "device time" is partly scheduling and
                // the real device queue is shallower than qd suggests.
                std::ostringstream rqblk;
                {
                    const unsigned long long rq_now = reader_rq_ns();
                    const unsigned long long drq = rq_now - rq_prev;
                    rq_prev = rq_now;
                    const double dwall_s = 1.0;  // window cadence
                    rqblk << " | rdrq[" << std::fixed << std::setprecision(2)
                          << (double)drq / 1e9 / dwall_s << "thr";
                    if (dr > 0)
                        rqblk << " " << std::setprecision(1)
                              << (double)drq / 1000.0 / dr << "us/get";
                    rqblk << " ]" << std::defaultfloat;
                }
                // Per-class cpu vs runqueue wait, in thread-equivalents (ns/s / 1e9).
                // cpu tells you who is burning the cores; rq tells you who is paying
                // for it. A class with high rq and low cpu is a victim, not a cause.
                std::ostringstream schblk;
                {
                    auto sched_now = sched_by_tid();
                    struct Agg { double cpu, rq; int n; };
                    std::map<std::string, Agg> agg;
                    int arrived = 0, departed = 0;
                    for (const auto& kv : sched_now) {
                        auto pit = sched_prev.find(kv.first);
                        if (pit == sched_prev.end()) { ++arrived; continue; }  // no baseline
                        Agg& a = agg[kv.second.name];
                        a.cpu += double(kv.second.cpu_ns - pit->second.cpu_ns) / 1e9;
                        a.rq  += double(kv.second.rq_ns  - pit->second.rq_ns)  / 1e9;
                        a.n   += 1;
                    }
                    for (const auto& kv : sched_prev)
                        if (sched_now.find(kv.first) == sched_now.end()) ++departed;
                    std::vector<std::pair<double, std::string>> rows;
                    double tot_cpu = 0, tot_rq = 0;
                    for (const auto& kv : agg) {
                        tot_cpu += kv.second.cpu;
                        tot_rq += kv.second.rq;
                        if (kv.second.cpu < 0.005 && kv.second.rq < 0.005) continue;
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "%s:n%d/cpu%.2f/rq%.2f",
                                      kv.first.c_str(), kv.second.n, kv.second.cpu, kv.second.rq);
                        rows.emplace_back(kv.second.rq, std::string(buf));
                    }
                    std::sort(rows.begin(), rows.end(),
                              [](const auto& a, const auto& b) { return a.first > b.first; });
                    schblk << " | sched[";
                    for (const auto& r : rows) schblk << " " << r.second;
                    schblk << " || SUM cpu" << std::fixed << std::setprecision(2) << tot_cpu
                           << "/rq" << tot_rq;
                    if (arrived || departed)
                        schblk << " churn+" << arrived << "/-" << departed;
                    schblk << " ]" << std::defaultfloat;
                    sched_prev = std::move(sched_now);
                }
                std::ostringstream cqblk;
                {
                    const auto h_now = axiom::IoAccount::Instance().HistSnapshot();
                    bool any = false;
                    std::ostringstream body;
                    for (int b = 0; b < axiom::IoAccount::kCmpBuckets; ++b) {
                        const uint64_t dn = h_now.n[b] - cq_prev.n[b];
                        if (dn == 0) continue;
                        const uint64_t dns = h_now.ns[b] - cq_prev.ns[b];
                        any = true;
                        body << " q" << b << (b == axiom::IoAccount::kCmpBuckets - 1 ? "+" : "")
                             << "=" << std::fixed << std::setprecision(1)
                             << (double)dns / (double)dn / 1000.0 << "us/" << dn
                             << "/mx" << std::setprecision(0)
                             << (double)h_now.max_ns[b] / 1000.0;
                    }
                    if (any) cqblk << " | getrd-vs-cmpq[" << body.str() << " ]"
                                   << std::defaultfloat;
                    cq_prev = h_now;
                }
                // CPU side, to settle whether the low-queue-depth classes are
                // CPU-bound or blocked. cores = process on-CPU seconds per wall
                // second (so 8.0 means the box is full); per class, cpu% is the
                // fraction of the worker body's wall time spent executing.
                std::ostringstream cpublk;
                {
                    const double pc_now = axiom::CpuAccount::ProcCpuSeconds();
                    const auto now_tp = std::chrono::steady_clock::now();
                    const double dwall =
                        std::chrono::duration<double>(now_tp - cpu_prev_tp).count();
                    cpublk << " | cpu[ cores=" << std::fixed << std::setprecision(2)
                           << (dwall > 0 ? (pc_now - cpu_prev_s) / dwall : 0.0);
                    for (int cc = 0; cc < axiom::CpuAccount::kNumCpuClasses; ++cc) {
                        const auto k = static_cast<axiom::CpuAccount::Class>(cc);
                        const auto& ctr = axiom::CpuAccount::Instance()[k];
                        const uint64_t c_ns = ctr.cpu_ns.load(std::memory_order_relaxed);
                        const uint64_t w_ns = ctr.wall_ns.load(std::memory_order_relaxed);
                        const uint64_t dc = c_ns - cpu_prev_cls[cc];
                        const uint64_t dw = w_ns - wall_prev_cls[cc];
                        cpu_prev_cls[cc] = c_ns;
                        wall_prev_cls[cc] = w_ns;
                        if (dw == 0) continue;
                        cpublk << " " << axiom::CpuAccount::Name(k) << "="
                               << std::setprecision(0) << (100.0 * dc / dw) << "%cpu"
                               << "/" << std::setprecision(1) << (dw / 1e9) << "s";
                    }
                    // Memtable lock contention, exact: contended/total for the
                    // exclusive (Put) and shared (Get probe) directions. This is
                    // what says whether the 18.4% of CPU in locks is writers
                    // fighting readers, readers fighting writers, or neither.
                    const auto lk = axiom::Memtable::GetLockStats();
                    const uint64_t dea = lk.ex_acq - lk_prev.ex_acq;
                    const uint64_t dec = lk.ex_contend - lk_prev.ex_contend;
                    const uint64_t dsa = lk.sh_acq - lk_prev.sh_acq;
                    const uint64_t dsc = lk.sh_contend - lk_prev.sh_contend;
                    lk_prev = lk;
                    cpublk << " mt-ex=" << std::setprecision(2)
                           << (dea ? 100.0 * dec / dea : 0.0) << "%of"
                           << (uint64_t)(dea / report_s) << "/s"
                           << " mt-sh=" << (dsa ? 100.0 * dsc / dsa : 0.0) << "%of"
                           << (uint64_t)(dsa / report_s) << "/s";
                    // WRITE-PATH BLOCKED TIME for this window, in thread-seconds
                    // per wall-second: directly comparable to the 8 writer
                    // threads available. This is what says whether a collapse
                    // window is writers waiting on the global active_set_mutex_,
                    // on admission control, or inside a rotation.
                    const auto st = db.GetStallTotals();
                    const double bps = double(st.bp_ns  - st_prev.bp_ns)  / 1e9 / report_s;
                    const double sts = double(st.set_ns - st_prev.set_ns) / 1e9 / report_s;
                    const double rts = double(st.rot_ns - st_prev.rot_ns) / 1e9 / report_s;
                    const double ims = double(st.immut_ns - st_prev.immut_ns) / 1e9 / report_s;
                    const double wls = double(st.wal_ns - st_prev.wal_ns) / 1e9 / report_s;
                    const uint64_t dsn = st.set_n - st_prev.set_n;
                    const uint64_t drn = st.rot_n - st_prev.rot_n;
                    const uint64_t din = st.immut_n - st_prev.immut_n;
                    const uint64_t dwn = st.wal_n - st_prev.wal_n;
                    st_prev = st;
                    const double mtl = double(lk.ex_wait_ns - lk_prev_wait) / 1e9 / report_s;
                    lk_prev_wait = lk.ex_wait_ns;
                    cpublk << " blk[ bp=" << std::setprecision(2) << bps
                           << " setmx=" << sts << "thr(" << (uint64_t)(dsn / report_s) << "/s)"
                           << " walring=" << wls << "thr(" << (uint64_t)(dwn / report_s) << "/s)"
                           << " mtlock=" << mtl << "thr"
                           << " immut=" << ims << "thr(" << din << ")"
                           << " rot=" << rts << "thr(" << drn << ")" << " ]";
                    cpublk << " ]" << std::defaultfloat;
                    cpu_prev_s = pc_now;
                    cpu_prev_tp = now_tp;
                }
                // SEGMENT OCCUPANCY OVER TIME (AXIOM_SEG_TRACE=1).
                // The end-of-run figure is a POST-DRAIN sample -- the instant with the fewest
                // entries against unchanged slot space, so "empty segments" is at its maximum
                // there (measured 56 of 97, 2.137 b/e). Mid-churn the spares are often
                // populated, so the steady-state reclaim is smaller. Sampling per window is
                // the only way to get the distribution rather than one favourable endpoint.
                // Cost: one RCU-guarded walk of attached chunks (~400k reads, ~4 ms) per
                // window, so it is opt-in and never on for a timed arm.
                static const bool seg_trace = [] {
                    const char* e = std::getenv("AXIOM_SEG_TRACE"); return e && e[0] == '1';
                }();
                // RUNNING MAXIMUM, not a sampled one. The peak-memory instant is the claim
                // ("below 10 bits/entry at peak footprint"), and a 5s -- or even 1s -- grid
                // only ever finds a lower bound on the peak: the true maximum can fall
                // between samples. Tracking max(total_bytes) across every observation, and
                // recording the entry count AT that instant, makes the reported peak exact
                // to the sampling of this loop rather than approximate.
                static double s_peak_bytes = 0.0, s_peak_be = 0.0, s_peak_t = 0.0;
                static uint64_t s_peak_entries = 0, s_peak_accounting_entries = 0;
                static uint64_t s_peak_dup_entries = 0, s_peak_stage_entries = 0;
                static uint64_t s_peak_retire_entries = 0, s_peak_retire_buf = 0;
                static uint64_t s_peak_retire_tab = 0, s_peak_stage_tab = 0;
                static uint64_t s_peak_empty_tab = 0;
                if (seg_trace) {
                    if (auto* tp = db.GetTRLMap()) {
                        const auto sb = tp->GetMemoryBreakdown();
                        const uint64_t empty_segs =
                            sb.attached_segs > sb.useful_segs ? sb.attached_segs - sb.useful_segs : 0;
                        // Migration staging is a MOVE: copied old chunks are
                        // freed as staging fills, so those entries remain part
                        // of the logical denominator.  Only source routes that
                        // coexist with replacements are inflation.
                        const uint64_t accounting_entries =
                            sb.entries > sb.duplicate_entries
                                ? sb.entries - sb.duplicate_entries : 1;
                        const double ent = static_cast<double>(accounting_entries);
                        std::cout << "  SEG [" << elapsed() << " s] entries=" << sb.entries
                                  << " accounting_e=" << accounting_entries
                                  << " dup_e=" << sb.duplicate_entries
                                  << " attached=" << sb.attached_segs
                                  << " useful=" << sb.useful_segs
                                  << " empty=" << empty_segs
                                  << " empty_be=" << (8.0 * empty_segs * sb.seg_bytes / ent)
                                  // FULL per-entry cost at THIS instant, not just the
                                  // reclaimable part. The published 10.557 is a POST-DRAIN
                                  // number -- fewest entries against unchanged slot space.
                                  // buf_be varies with the level mix (bitsPerEntry spans
                                  // la 4..10), so it must be measured per sample rather
                                  // than carried over from the settled snapshot.
                                  << " buf_used_be=" << (8.0 * sb.buffer_used_bytes / ent)
                                  << " buf_be=" << (8.0 * sb.buffer_cap_bytes / ent)
                                  << " buf_slack_be="
                                  << (8.0 * (sb.buffer_cap_bytes - sb.buffer_used_bytes) / ent)
                                  << " live_e=" << sb.live_entries
                                  << " stage_e=" << sb.staging_entries
                                  << " retire_e=" << sb.retiring_entries
                                  << " retire_bufMB=" << (sb.retiring_buffer_cap_bytes / 1e6)
                                  << " retire_tabMB=" << (sb.retiring_table_bytes / 1e6)
                                  << " tab_mainMB=" << (sb.main_table_bytes / 1e6)
                                  << " tab_stageMB=" << (sb.staging_table_bytes / 1e6)
                                  << " tab_emptyMB=" << (sb.empty_table_bytes / 1e6)
                                  << " live_bufMB=" << (sb.live_buffer_cap_bytes / 1e6)
                                  << " stage_bufMB=" << (sb.staging_buffer_cap_bytes / 1e6)
                                  << " tab_be=" << (8.0 * sb.table_bytes / ent)
                                  << " lock_be=" << (8.0 * sb.lock_bytes / ent)
                                  << " total_be="
                                  << (8.0 * (sb.buffer_cap_bytes + sb.table_bytes +
                                             sb.seg_slack_bytes + sb.lock_bytes) / ent)
                                  << " allocs=" << sb.seg_allocs
                                  << " frees=" << sb.seg_frees
                                  << " rebuilds=" << sb.layout_rebuilds
                                  << " mig=" << (sb.migrating ? 1 : 0)
                                  << " migd=" << sb.mig_flips_walk << std::endl;
                        const double tot_b = (double)(sb.buffer_cap_bytes + sb.table_bytes +
                                                      sb.seg_slack_bytes + sb.lock_bytes);
                        if (tot_b > s_peak_bytes) {
                            s_peak_bytes = tot_b; s_peak_entries = sb.entries;
                            s_peak_accounting_entries = accounting_entries;
                            s_peak_dup_entries = sb.duplicate_entries;
                            s_peak_stage_entries = sb.staging_entries;
                            s_peak_retire_entries = sb.retiring_entries;
                            s_peak_retire_buf = sb.retiring_buffer_cap_bytes;
                            s_peak_retire_tab = sb.retiring_table_bytes;
                            s_peak_stage_tab = sb.staging_table_bytes;
                            s_peak_empty_tab = sb.empty_table_bytes;
                            s_peak_be = 8.0 * tot_b / ent; s_peak_t = elapsed();
                        }
                        std::cout << "  SEGPEAK bytes=" << (uint64_t)s_peak_bytes
                                  << " MB=" << (s_peak_bytes / 1e6)
                                  << " entries=" << s_peak_entries
                                  << " accounting_e=" << s_peak_accounting_entries
                                  << " dup_e=" << s_peak_dup_entries
                                  << " stage_e=" << s_peak_stage_entries
                                  << " retire_e=" << s_peak_retire_entries
                                  << " retire_bufMB=" << (s_peak_retire_buf / 1e6)
                                  << " retire_tabMB=" << (s_peak_retire_tab / 1e6)
                                  << " stage_tabMB=" << (s_peak_stage_tab / 1e6)
                                  << " empty_tabMB=" << (s_peak_empty_tab / 1e6)
                                  << " be_at_peak=" << s_peak_be
                                  << " t=" << s_peak_t << std::endl;
                        // WORST RATIO, WITH ITS MATERIALITY. SEGPEAK answers "how many
                        // bytes at most"; this answers the other failure mode -- a high
                        // bits/entry excursion -- while carrying the bytes and entry
                        // count from the SAME sample, so a reader can tell a real
                        // excursion (high be AND high MB) from a low-denominator
                        // instant (high be, trivial MB) without a story. Now that the
                        // breakdown includes migration staging, both sides of the
                        // ratio are honest even mid-migration.
                        static double s_worst_be = 0.0, s_worst_bytes = 0.0, s_worst_t = 0.0;
                        static uint64_t s_worst_entries = 0, s_worst_accounting_entries = 0;
                        static uint64_t s_worst_dup_entries = 0, s_worst_stage_entries = 0;
                        static uint64_t s_worst_retire_entries = 0, s_worst_retire_buf = 0;
                        static uint64_t s_worst_retire_tab = 0, s_worst_stage_tab = 0;
                        static uint64_t s_worst_empty_tab = 0;
                        static bool s_worst_mig = false;
                        const double be_now = 8.0 * tot_b / ent;
                        if (be_now > s_worst_be) {
                            s_worst_be = be_now; s_worst_bytes = tot_b;
                            s_worst_entries = sb.entries; s_worst_t = elapsed();
                            s_worst_accounting_entries = accounting_entries;
                            s_worst_dup_entries = sb.duplicate_entries;
                            s_worst_stage_entries = sb.staging_entries;
                            s_worst_retire_entries = sb.retiring_entries;
                            s_worst_retire_buf = sb.retiring_buffer_cap_bytes;
                            s_worst_retire_tab = sb.retiring_table_bytes;
                            s_worst_stage_tab = sb.staging_table_bytes;
                            s_worst_empty_tab = sb.empty_table_bytes;
                            s_worst_mig = sb.migrating;
                        }
                        std::cout << "  SEGWORST be=" << s_worst_be
                                  << " MB=" << (s_worst_bytes / 1e6)
                                  << " entries=" << s_worst_entries
                                  << " accounting_e=" << s_worst_accounting_entries
                                  << " dup_e=" << s_worst_dup_entries
                                  << " stage_e=" << s_worst_stage_entries
                                  << " retire_e=" << s_worst_retire_entries
                                  << " retire_bufMB=" << (s_worst_retire_buf / 1e6)
                                  << " retire_tabMB=" << (s_worst_retire_tab / 1e6)
                                  << " stage_tabMB=" << (s_worst_stage_tab / 1e6)
                                  << " empty_tabMB=" << (s_worst_empty_tab / 1e6)
                                  << " mig=" << (s_worst_mig ? 1 : 0)
                                  << " t=" << s_worst_t << std::endl;
                    }
                }
                std::cout << "  [" << elapsed() << " s] w/s=" << (uint64_t)(dw / report_s)
                          << " r/s=" << (uint64_t)(dr / report_s)
                          << " lat=" << lat_us << "us"
                          << " wasted-probes/get=" << miss_rate
                          << probes.str()
                          << " negwin[n=" << neg_dn
                          << " query-fpr=" << (neg_dn ? 100.0 * neg_dfp / neg_dn : 0.0)
                          << "% mean-cands=" << (neg_dn ? double(neg_dc) / neg_dn : 0.0)
                          << "]"
                          << " miss=" << read_miss.load()
                          << ioblk.str()
                          << rqblk.str()
                          << schblk.str()
                          << cqblk.str()
                          << cpublk.str()
                          << " | " << db.CompactionStateString()
                          << " | " << db.WriteStallDiagString()
                          << widths.str() << std::endl;
                last_r = r; last_w = w; last_rns = rns; rs_prev = rs;
                neg_prev_total = neg_now_total;
                neg_prev_fp = neg_now_fp;
                neg_prev_cands = neg_now_cands;
            }
        });

        // Churn writers. --churn-threads N (default 1) — the churn phase used to
        // be SINGLE-THREADED while the load phase ran --load-threads writers,
        // which made every load-vs-churn throughput comparison meaningless: the
        // 1.8M/s load vs ~0.65M/s churn "regression" was 8 writers vs 1, and it
        // is why neither CPU (5.4/8 cores) nor disk (474 of 696 MB/s) was
        // saturated during churn — one thread cannot offer enough work.
        //
        // Thread 0 keeps the exact original behavior and remains the SOLE owner
        // of insert_cursor and live_count: readers treat keys [0, live_count) as
        // live, so if several threads advanced that watermark a reader could
        // probe a key whose Put had not happened yet and report a false miss.
        // The extra threads therefore do UPDATES ONLY (re-Put keys already
        // live), which is what exercises the write path, flush and compaction;
        // growth stays on thread 0.
        const int cw = std::max(1, churn_threads);
        std::atomic<int64_t> churn_remaining{churn_ops};
        // --write-rate-mb: cap writer bandwidth. RocksDB's readwhilewriting (Test 6)
        // pins its writer at MB_WRITE_PER_SEC=2 precisely so the reported number is READ
        // throughput under a realistic background compaction load, rather than read
        // throughput in a system whose writers are running flat out. Our "get threads
        // are free" result was measured in the latter regime, which is why it needs
        // re-testing here. Paced per thread against nominal logical bytes (mean kv is
        // ~96B: key plus a 16-128B value), matching how MB_WRITE_PER_SEC is counted.
        constexpr double kNominalKvBytes = 96.0;
        auto pace_writer = [&](uint64_t my_ops, std::chrono::steady_clock::time_point t0) {
            if (write_rate_mb <= 0.0) return;
            const double per_thread_bps = write_rate_mb * 1e6 / std::max(1, cw);
            const double target_s = double(my_ops) * kNominalKvBytes / per_thread_bps;
            const double actual_s =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (target_s > actual_s)
                std::this_thread::sleep_for(std::chrono::duration<double>(target_s - actual_s));
        };

        std::vector<std::thread> churners;
        for (int t = 1; t < cw; t++) {
            churners.emplace_back([&, t]() {
                pthread_setname_np(pthread_self(), "axiom-put");
                // Complement of AXIOM_READER_CPUS: writers get the cores readers do not.
                // Partitioning only works if BOTH sides are confined -- otherwise writers
                // still land on the reserved cores and the reservation buys nothing.
                if (const char* rc = std::getenv("AXIOM_READER_CPUS")) {
                    const int ncpu = static_cast<int>(std::thread::hardware_concurrency());
                    int n = std::atoi(rc);
                    if (n > 0 && n < ncpu) {
                        cpu_set_t set;
                        CPU_ZERO(&set);
                        for (int c = 0; c < ncpu - n; ++c) CPU_SET(c, &set);
                        pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
                    }
                }
                std::mt19937_64 r(seed * 7919ull + 104729ull * (uint64_t)t);
                LatencyHistogram* lat = put_lat_hist.NewThreadHistogram();
                const auto t0 = std::chrono::steady_clock::now();
                uint64_t my_ops = 0;
                for (;;) {
                    if (churn_remaining.fetch_sub(1, std::memory_order_relaxed) <= 0) break;
                    const uint64_t n = live_count.load(std::memory_order_acquire);
                    if (n == 0) continue;
                    const auto s0 = std::chrono::steady_clock::now();
                    do_put(keys[r() % n], r);
                    lat->Add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - s0).count());
                    writes.fetch_add(1, std::memory_order_relaxed);
                    pace_writer(++my_ops, t0);
                }
            });
        }
        size_t insert_cursor = (size_t)load_n;
        LatencyHistogram* main_put_lat = put_lat_hist.NewThreadHistogram();
        const auto main_put_t0 = std::chrono::steady_clock::now();
        uint64_t main_put_ops = 0;
        for (;;) {
            if (churn_remaining.fetch_sub(1, std::memory_order_relaxed) <= 0) break;
            uint64_t n = live_count.load(std::memory_order_acquire);
            // --fixed-keyspace forces pure overwrite: RocksDB's canonical `overwrite`
            // (Test 5) holds the key space constant so DB size and LSM shape are stable
            // for the whole measurement. Growing mid-run reshapes the tree underneath
            // the numbers -- we watched L2 and L3 widen during the ABBA churn phases,
            // which puts structural change inside what gets reported as steady state.
            bool update = fixed_keyspace ||
                          ((rng() % 1000) < (uint64_t)(update_frac * 1000) && n > 0);
            if (update && n == 0) update = false;
            const auto s0 = std::chrono::steady_clock::now();
            if (update) {
                do_put(keys[rng() % n], rng);
            } else {
                do_put(keys[insert_cursor], rng);
                insert_cursor++;
                live_count.store((uint64_t)insert_cursor, std::memory_order_release);
            }
            main_put_lat->Add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - s0).count());
            writes.fetch_add(1, std::memory_order_relaxed);
            pace_writer(++main_put_ops, main_put_t0);
        }
        for (auto& th : churners) th.join();
        const uint64_t live_keys = live_count.load(std::memory_order_acquire);
        axiom::IoAccount::Instance().DumpCmpPressurePercentiles(std::cout);
        std::cout << "  [" << elapsed() << " s] churn done (" << live_keys
                  << " live keys); draining..." << std::endl;
        // ON-DISK BYTES, BROKEN OUT BY KIND, AT EXACTLY THIS INSTANT.
        //
        // WHY HERE AND NOT AFTER THE DRAIN. bench/rocks_churn reads
        // rocksdb.total-sst-files-size immediately after its churners join, with no wait
        // for compaction to quiesce, and that property counts obsolete-but-undeleted SSTs.
        // Measuring axiom after ITS drain would compare a settled tree against a tree still
        // carrying debt and would flatter us. Same instant, same inclusiveness.
        //
        // WHY BY EXTENSION. The existing diskMB field sums every file in the directory --
        // SSTs, WAL and .trl routing segments together -- and it is sampled inside a drain
        // loop. Quoting it as space amplification is wrong twice over (wrong contents,
        // arbitrary phase); doing so produced a 2.636x figure against a true 1.236x.
        // Only the .sst total is comparable to rocks; the rest is reported so the whole
        // cost is visible rather than hidden.
        {
            uint64_t sst_b = 0, trl_b = 0, wal_b = 0, other_b = 0;
            uint64_t sst_n = 0, trl_n = 0, wal_n = 0;
            for (const auto& e : axiom::storage::fs::directory_iterator(data_dir)) {
                std::error_code ec2;
                if (!e.is_regular_file(ec2)) continue;
                const uint64_t sz = e.file_size(ec2);
                const std::string ext = e.path().extension().string();
                if (ext == ".sst")      { sst_b += sz; ++sst_n; }
                else if (ext == ".trl") { trl_b += sz; ++trl_n; }
                else if (ext == ".wal" || ext == ".log") { wal_b += sz; ++wal_n; }
                else                     other_b += sz;
            }
            const double logical = static_cast<double>(live_keys) * 96.0;  // 24B key + 72B mean value
            std::cout << "DISKBYTES sst=" << sst_b << " (" << sst_n << " files)"
                      << " trl=" << trl_b << " (" << trl_n << ")"
                      << " wal=" << wal_b << " (" << wal_n << ")"
                      << " other=" << other_b
                      << " total=" << (sst_b + trl_b + wal_b + other_b)
                      << " live_keys=" << live_keys
                      << " logical_bytes=" << static_cast<uint64_t>(logical)
                      << " sst_spamp=" << (logical > 0 ? sst_b / logical : 0.0)
                      << " total_spamp=" << (logical > 0 ? (sst_b + trl_b + wal_b + other_b) / logical : 0.0)
                      << std::endl;
        }
        // Writers have joined, so the put histogram is stable here. Printed BEFORE the
        // drain so it describes the churn phase alone -- the drain has no writers and
        // folding it in would dilute exactly the tail we are trying to see.
        put_lat_hist.Print("CHURN put-latency");
        db.ForceFlush();
        drain_throttle.store(true, std::memory_order_relaxed);
        {
            int stable = 0, waited = 0;
            while (stable < 5 && waited < 6000) {  // cap ~600s so a stuck governor can't hang the run silently
                const size_t fq = db.GetFlushQueueSize();
                const bool cq = db.CompactionQuiescent();
                const bool gs = db.GetTRLMap()->GovernorSettled();
                if (fq == 0 && cq && gs) stable++;
                else stable = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                waited++;
                if (waited % 100 == 0) {
                    uint64_t ssts = 0, mb = 0;
                    for (const auto& e : axiom::storage::fs::directory_iterator(data_dir)) {
                        std::error_code ec2;
                        if (!e.is_regular_file(ec2)) continue;
                        mb += e.file_size(ec2) >> 20;
                        if (e.path().extension() == ".sst") ssts++;
                    }
                    std::cout << "  [" << elapsed() << " s] final draining: flushq=" << fq
                              << " compaction=" << (cq ? "quiescent" : "busy")
                              << " governor=" << (gs ? "settled" : "pending")
                              << " stable=" << stable << "/5"
                              << " ssts=" << ssts << " diskMB=" << mb
                              << " " << db.CompactionStateString()
                              << " | " << db.WriteStallDiagString()
                              << "| " << db.GetTRLMap()->DrainDiagString() << std::endl;
                }
            }
            if (stable < 5)
                std::cout << "  [" << elapsed() << " s] final drain TIMED OUT (governor or compaction never settled)" << std::endl;
        }
        stop_readers.store(true);
        for (auto& th : readers) th.join();
        get_lat_hist.Print("GET  latency     ");
        for (auto& th : negprobers) th.join();
        for (auto& th : orderprobes) th.join();
        stop_reporter.store(true);
        reporter.join();

        // Settle the governor before measuring: StopLevelLoadWorkers finishes any
        // in-flight migration and joins the worker, so the TRLMap layout is frozen
        // and the per-component (buffers/tables) split is captured at a stable
        // state instead of mid-migration.
        db.GetTRLMap()->StopLevelLoadWorkers();

        // RSS after execution (post-churn drain quiesced, writers+readers stopped,
        // governor settled) but BEFORE the verification scans below (the at-rest
        // sweep would warm the page/block cache and inflate resident memory).
        // Decomposed and printed HERE so the numbers land immediately, ahead of any
        // sweep.
        const uint64_t rss1_kb = proc_kb("VmRSS");
        {
            uint64_t rss1_smaps = 0, anon1_kb = 0; proc_smaps(rss1_smaps, anon1_kb);
            auto* trl_p = db.GetTRLMap();
            const auto trl_mem = trl_p->GetMemoryBreakdown();
            // TRLMap breakdown. SST fences belong to the storage layer and are
            // deliberately excluded from every TRLMap bit-cost calculation.
            // Entry buffer per-entry bits: bpe = 1 continuation + lookaheadBits +
            // valueBits. Split the buffer into value payload vs filter bits by that
            // ratio per level, then add physically attached chunk metadata.
            double value_bytes = 0.0, filter_bytes = 0.0;
            for (const auto& ll : trl_p->GetLevelLayout()) {
                const double cap = (double)trl_p->GetLevelEntriesCapacityBytes(ll.levelIdx);
                if (ll.bitsPerEntry == 0) continue;
                const double vshare = (double)ll.cfg.valueBits / (double)ll.bitsPerEntry;
                value_bytes  += cap * vshare;
                filter_bytes += cap * (1.0 - vshare);  // continuation + lookahead
            }
            const double buffers_bytes = value_bytes + filter_bytes;  // == GetTotalEntriesCapacityBytes()
            const double tables_bytes = static_cast<double>(
                trl_mem.table_bytes + trl_mem.seg_slack_bytes);
            // Per-chunk lock array (one atomic<uint8_t> per chunk) — TRLMap-internal
            // concurrency state, so it counts toward the map's cost even though the
            // analytical GetTotalEntriesCapacityBytes excludes it. Tiny (~1 B/chunk).
            const double locks_bytes = static_cast<double>(trl_mem.lock_bytes);
            const double trlmap_bytes = buffers_bytes + tables_bytes + locks_bytes;
            const double memtable_bytes = (double)config.max_memtable_size;
            const double GB = 1073741824.0;
            const double N = (double)live_keys;
            const double d_total = (double)((int64_t)rss1_smaps - (int64_t)rss0_smaps) * 1024.0;
            const double d_anon  = (double)((int64_t)anon1_kb   - (int64_t)anon0_kb)   * 1024.0;
            const double d_file  = d_total - d_anon;
            const double residual = d_anon - trlmap_bytes - memtable_bytes;
            // PER-ENTRY is the primary denominator. The map stores one entry per
            // PHYSICAL KV on disk, so its size tracks the disk population, not the
            // live-key count -- those differ by the LSM's space amplification
            // (measured 1.67x here: 83.27M entries for 50M live keys, five runs
            // live). Dividing by live keys reports 20.15 "b/k" for a structure that
            // actually costs 12.10 bits per thing it stores, and invents a budget
            // overrun that does not exist. Both are printed; per-entry leads.
            double total_entries = 0.0;
            for (const auto& ll : trl_p->GetLevelLayout())
                total_entries += (double)trl_p->GetLevelPackedEntryCount(ll.levelIdx);
            if (total_entries <= 0.0) total_entries = N;  // pre-insert safety
            auto bpe = [&](double bytes) { return 8.0 * bytes / total_entries; };
            auto bpk = [&](double bytes) { return 8.0 * bytes / N; };
            std::cout << "  === RSS decomposition (post-drain, pre-verification), live keys "
                      << live_keys << " ===" << std::endl;
            std::cout << "  VmRSS0 " << (rss0_kb/1048576.0) << " GB, VmRSS1 " << (rss1_kb/1048576.0)
                      << " GB, VmHWM " << (proc_kb("VmHWM")/1048576.0) << " GB" << std::endl;
            std::cout << "  delta whole-DB  : " << (d_total/GB) << " GB = " << bpk(d_total) << " bits/key" << std::endl;
            std::cout << "  delta anon(heap): " << (d_anon/GB) << " GB = " << bpk(d_anon)
                      << " bits/key  [real, non-reclaimable]" << std::endl;
            std::cout << "  delta file-back : " << (d_file/GB) << " GB = " << bpk(d_file)
                      << " bits/key  [mmap'd SSTs, reclaimable OS cache]" << std::endl;
            std::cout << "  anon attribution (analytical, resident~=allocated):" << std::endl;
            std::cout << "    entries " << (uint64_t)total_entries << " for " << live_keys
                      << " live keys (space amp " << (total_entries / N) << "x)" << std::endl;
            std::cout << "    PER ENTRY: entry buffers " << bpe(buffers_bytes)
                      << " = value-payload " << bpe(value_bytes)
                      << " + filter[la+cont] " << bpe(filter_bytes)
                      << " | chunk tables " << bpe(tables_bytes)
                      << " | locks " << bpe(locks_bytes) << std::endl;
            std::cout << "    => TRLMap TOTAL " << bpe(trlmap_bytes)
                      << " bits/entry (filter " << bpe(filter_bytes + tables_bytes + locks_bytes)
                      << " + values " << bpe(value_bytes) << ")" << std::endl;
            std::cout << "    per-live-key (space-amp inflated, NOT the budget metric):"
                      << " filter proper " << bpk(filter_bytes + tables_bytes + locks_bytes)
                      << " | values " << bpk(value_bytes)
                      << " | TRLMap total " << bpk(trlmap_bytes) << std::endl;
            std::cout << "    memtable " << (memtable_bytes/GB) << " GB | residual/frag "
                      << (residual/GB) << " GB = " << bpk(residual) << " b/k" << std::endl;
            PrintGlibcMallocHeapStats("post-drain");
            // Rinne pool committed-page accounting (read-only diagnostic, stderr):
            // ghost slabs = compacted-away-from but still committed (pool-retained
            // slack the online compactor is expected to bound); active window =
            // live slabs. Compare TOTAL committed against the TRLMap's used entry
            // bytes to attribute pool-side residency. glibc malloc_trim cannot see
            // any of this.
            rinne_dump_pool_stats();
#if defined(__linux__) && defined(__GLIBC__)
            // Return allocator free-bin slack to the OS and re-measure: the drop is
            // reclaimable (freed-but-retained) memory; what remains is the true
            // unreturnable resident footprint. Distinguishes "allocator is holding
            // freed churn memory" from "we genuinely need this much".
            malloc_trim(0);
            const uint64_t rssT_kb = proc_kb("VmRSS");
            uint64_t rssT_smaps = 0, anonT_kb = 0; proc_smaps(rssT_smaps, anonT_kb);
            const double dT_total = (double)((int64_t)rssT_smaps - (int64_t)rss0_smaps) * 1024.0;
            const double dT_anon  = (double)((int64_t)anonT_kb   - (int64_t)anon0_kb)   * 1024.0;
            std::cout << "  after malloc_trim(0): VmRSS " << (rssT_kb/1048576.0)
                      << " GB | delta whole-DB " << (dT_total/GB) << " GB = " << bpk(dT_total)
                      << " b/k | delta anon " << (dT_anon/GB) << " GB = " << bpk(dT_anon)
                      << " b/k  (drop vs above = returnable allocator slack)" << std::endl;
            PrintGlibcMallocHeapStats("post-trim");
            // Post-trim resident attribution, mapping by mapping: every anon
            // region with meaningful RSS, so the residual (post-trim minus
            // routing) is attributed to named memory, not guessed at. The big
            // regions identify themselves by virtual size: the Rinne handle
            // table is a 1TB NORESERVE mmap, megaslabs are large fixed
            // regions, [heap] is glibc, thread stacks are ~8MB each.
            {
                axiom::storage::ifstream sm("/proc/self/smaps");
                std::string line;
                struct Reg { uint64_t va_kb=0, rss_kb=0; std::string name; };
                std::vector<Reg> regs;
                Reg cur; bool have = false;
                while (std::getline(sm, line)) {
                    // Header lines: "addr-addr perms offset dev inode [path]".
                    // Field lines ("Rss:  12 kB") start with an uppercase
                    // letter; headers start with a hex digit and have '-'
                    // before the first space.
                    const size_t sp0 = line.find(' ');
                    const size_t dash0 = line.find('-');
                    if (!line.empty() && isxdigit(static_cast<unsigned char>(line[0])) &&
                        dash0 != std::string::npos && sp0 != std::string::npos && dash0 < sp0) {
                        if (have && cur.rss_kb >= 2048) regs.push_back(cur);
                        cur = Reg{}; have = true;
                        // range
                        const size_t dash = line.find('-');
                        const size_t sp = line.find(' ');
                        uint64_t a = strtoull(line.substr(0, dash).c_str(), nullptr, 16);
                        uint64_t b = strtoull(line.substr(dash + 1, sp - dash - 1).c_str(), nullptr, 16);
                        cur.va_kb = (b - a) / 1024;
                        const size_t last_sp = line.rfind(' ');
                        std::string nm = (last_sp + 1 < line.size()) ? line.substr(last_sp + 1) : "";
                        cur.name = nm.empty() ? "[anon]" : nm;
                    } else if (line.rfind("Rss:", 0) == 0) {
                        uint64_t v = 0; for (char c : line) if (c >= '0' && c <= '9') v = v * 10 + (c - '0');
                        cur.rss_kb = v;
                    }
                }
                if (have && cur.rss_kb >= 2048) regs.push_back(cur);
                std::sort(regs.begin(), regs.end(),
                          [](const Reg& x, const Reg& y) { return x.rss_kb > y.rss_kb; });
                std::cout << "  post-trim resident regions (rss>=2MB): " << std::endl;
                size_t shown = 0; uint64_t shown_rss = 0;
                for (const auto& r : regs) {
                    if (shown++ >= 15) break;
                    shown_rss += r.rss_kb;
                    std::cout << "    rss " << (r.rss_kb / 1024) << " MB | va "
                              << (r.va_kb / 1024) << " MB | " << r.name << std::endl;
                }
                std::cout << "    (top " << shown << " regions cover "
                          << (shown_rss / 1024) << " MB resident)" << std::endl;
            }
#endif
        }

        // Negative-FPR under active churn (measured while writers ran).
        {
            const uint64_t nt = neg_total.load();
            const double routing_fpr = nt ? 100.0 * (double)neg_routing_fp.load() / (double)nt : 0.0;
            const double mean_cands = nt ? (double)neg_cand_sum.load() / (double)nt : 0.0;
            {
                const uint64_t orr = order_rounds.load(std::memory_order_relaxed);
                const uint64_t ost = order_stale.load(std::memory_order_relaxed);
                const uint64_t omi = order_missing.load(std::memory_order_relaxed);
                std::cout << "  ORDERED-WRITE verifier: " << orr << " ordered same-key pairs"
                          << ", stale reads " << ost << ", missing " << omi
                          << (ost || omi ? "  *** STALE/LOST READ UNDER LOAD ***" : "  (clean)")
                          << std::endl;
            }
            std::cout << "  negative FPR (under churn): probes " << nt
                      << ", routing-FP " << neg_routing_fp.load() << " (" << routing_fpr
                      << "% of negatives get >=1 spurious candidate)"
                      << ", mean spurious candidates/negative " << mean_cands
                      << ", system-FP (wrong found) " << neg_system_fp.load() << std::endl;
        }

        // Post-quiescence existence sweep: every live key must be found at rest.
        // Splits transient-during-merge misses from real data loss.
        if (!skip_verify) {
            std::atomic<size_t> rest_missing_a{0};
            std::atomic<uint64_t> rest_swept{0};
            std::mutex miss_mu;
            std::vector<size_t> missing_idx;
            const int gt = std::max(1, get_threads);
            std::vector<std::thread> sweepers;
            for (int t = 0; t < gt; t++) {
                sweepers.emplace_back([&, t]() {
                    // NAMED: see the post-load sweep above. This is the quiesced regime,
                    // the one most worth profiling, and it was anonymous.
                    pthread_setname_np(pthread_self(), "axiom-arsweep");
                    std::vector<uint8_t> got2;
                    uint64_t local = 0;
                    for (size_t i = (size_t)t; i < (size_t)live_keys; i += (size_t)gt) {
                        std::error_code gerr;
                        if (!db.Get(keys[i].data(), keys[i].size(), got2, gerr)) {
                            rest_missing_a.fetch_add(1, std::memory_order_relaxed);
                            std::lock_guard<std::mutex> g(miss_mu);
                            missing_idx.push_back(i);
                        }
                        if (++local >= (1u << 18)) {
                            uint64_t s = rest_swept.fetch_add(local, std::memory_order_relaxed) + local;
                            local = 0;
                            if (t == 0)
                                std::cout << "  [" << elapsed() << " s] at-rest sweep "
                                          << s << "/" << live_keys << " ("
                                          << (100.0 * (double)s / (double)live_keys) << "%), missing "
                                          << rest_missing_a.load(std::memory_order_relaxed) << std::endl;
                        }
                    }
                    rest_swept.fetch_add(local, std::memory_order_relaxed);
                });
            }
            {
                // Per-second read metrics for the QUIESCED phase. This is the one regime
                // with zero write and zero compaction interference, and it was previously
                // invisible: the churn reporter has already stopped by this point.
                axiom::SweepReporter sr(db, "at-rest", gt);
                for (auto& th : sweepers) th.join();
            }
            const size_t rest_missing = rest_missing_a.load();
            std::cout << "  at-rest existence sweep: " << live_keys << " keys, missing "
                      << rest_missing << std::endl;
            {
                std::lock_guard<std::mutex> fl(g_missing_keys_mu);
                for (size_t i : missing_idx)
                    if (g_missing_keys.size() < 64)
                        g_missing_keys.emplace_back(i, std::string(
                            reinterpret_cast<const char*>(keys[i].data()), keys[i].size()));
            }
            if (!missing_idx.empty()) {
                size_t back = 0;
                std::vector<uint8_t> rg;
                for (size_t i : missing_idx) {
                    std::error_code re;
                    if (db.Get(keys[i].data(), keys[i].size(), rg, re)) ++back;
                }
                for (size_t i : missing_idx) {
                    const uint64_t h = db.GetTRLMap()->HashOfKey(keys[i].data(), keys[i].size());
                    std::cout << "  MAPSCAN idx " << i << " hash " << h << ":"
                              << db.GetTRLMap()->DebugScanChunkForHash(h) << std::endl;
                }
                std::cout << "  ZEROCAND at-rest: "
                          << db.GetReadStats().zero_cand_reappear
                          << " reads got no candidates then candidates on re-ask"
                          << std::endl;
                std::cout << "  REPROBE at-rest: " << back << "/" << missing_idx.size()
                          << " missing keys now FOUND ("
                          << (back == missing_idx.size()
                                  ? "all TRANSIENT: read-path/migration visibility"
                                  : "some PERMANENT: real route/data loss")
                          << ")" << std::endl;
            }
            // Settled negative-FPR sweep (fully quiesced state, best case): the
            // contrast to the under-churn number above.
            {
                const int gt = std::max(1, get_threads);
                const uint64_t n_neg = 2000000;
                std::atomic<uint64_t> rfp{0}, csum{0}, sfp{0};
                std::vector<std::thread> ns;
                for (int t = 0; t < gt; t++) {
                    ns.emplace_back([&, t]() {
                        std::mt19937_64 r(seed * 40507 + 3 + t);
                        std::vector<uint8_t> got;
                        for (uint64_t i = (uint64_t)t; i < n_neg; i += (uint64_t)gt) {
                            const std::vector<uint8_t> k = make_key(kNegBase + 500000000ULL + i, r);
                            auto cands = db.GetTRLMap()->Get(k.data(), k.size());
                            std::error_code gerr;
                            if (db.Get(k.data(), k.size(), got, gerr))
                                sfp.fetch_add(1, std::memory_order_relaxed);
                            if (!cands.empty()) {
                                rfp.fetch_add(1, std::memory_order_relaxed);
                                csum.fetch_add(cands.size(), std::memory_order_relaxed);
                            }
                        }
                    });
                }
                for (auto& th : ns) th.join();
                std::cout << "  negative FPR (at rest): probes " << n_neg
                          << ", routing-FP " << rfp.load() << " ("
                          << (100.0 * (double)rfp.load() / (double)n_neg)
                          << "% get >=1 spurious candidate), mean spurious cand/negative "
                          << ((double)csum.load() / (double)n_neg)
                          << ", system-FP " << sfp.load() << std::endl;
            }
            // Forensics for wrongly-unrouted keys stream SST data only. Runtime
            // .trl reads are forbidden, including on diagnostic failure paths.
            if (!missing_idx.empty()) {
                std::sort(missing_idx.begin(), missing_idx.end());
                std::map<std::vector<uint8_t>, size_t> want;
                for (size_t mi : missing_idx) {
                    const auto kr = keys[mi];
                    want[std::vector<uint8_t>(kr.data(), kr.data() + kr.size())] = mi;
                }
                std::map<size_t, std::vector<std::string>> located;
                namespace fs = std::filesystem;
                for (const auto& ent : fs::directory_iterator(data_dir)) {
                    if (ent.path().extension() != ".vpmeta") continue;
                    const std::string bid = ent.path().stem().string();
                    std::vector<std::string> ssts;
                    for (const auto& e2 : fs::directory_iterator(data_dir)) {
                        const std::string fn = e2.path().filename().string();
                        if (fn.size() > 4 && fn.rfind(bid + "-", 0) == 0 &&
                            e2.path().extension() == ".sst")
                            ssts.push_back(e2.path().string());
                    }
                    std::sort(ssts.begin(), ssts.end());
                    if (ssts.empty()) continue;
                    axiom::SortedRunReader rd;
                    if (!rd.Open(ssts, ent.path().string())) continue;
                    std::vector<uint8_t> k2, v2;
                    while (rd.Next(k2, v2)) {
                        auto it = want.find(k2);
                        if (it != want.end()) located[it->second].push_back(bid);
                    }
                }
                auto* trl_f = db.GetTRLMap();
                size_t shown = 0;
                for (size_t mi : missing_idx) {
                    if (shown++ >= 25) { std::cout << "  [rest-miss] ... ("
                        << missing_idx.size() << " total)" << std::endl; break; }
                    const auto& k = keys[mi];
                    const uint64_t h = trl_f->HashOfKey(k.data(), k.size());
                    auto cands = trl_f->Get(k.data(), k.size());
                    std::ostringstream line;
                    line << "  [rest-miss] idx=" << mi << " hash=" << std::hex << h << std::dec
                         << " cands=[";
                    for (auto c : cands) line << " " << c;
                    line << " ] data_in=[";
                    auto lit = located.find(mi);
                    if (lit != located.end()) {
                        for (const auto& b : lit->second) {
                            line << " " << b;
                        }
                    }
                    line << " ]";
                    std::cout << line.str() << std::endl;
                }
            }
        }
        const uint64_t misses = read_miss.load();
        const auto rs_final = db.GetReadStats();
        std::cout << "  churn reads: " << reads.load() << ", concurrent misses: " << misses
                  << ", reader transition re-probe passes: "
                  << rs_final.fallback_passes << std::endl;
        // READ AMPLIFICATION, decomposed. Measured 1.18 physical page reads per
        // Get against ~1.09 predicted from the routing FPR alone, and the ~0.09
        // gap must be attributed, not waved off:
        //   bucket_probes/get - 1  = spurious bucket probes (the filter's cost)
        //   page_reads/get - bucket_probes/get = extra pages INSIDE the right
        //   bucket (value continuation, record straddling a page boundary,
        //   forward scan past the nominated page)
        if (rs_final.gets > 0) {
            const double g = static_cast<double>(rs_final.gets);
            std::cout << "  read-amp: " << (rs_final.page_reads / g) << " page reads/get, "
                      << (rs_final.bucket_probes / g) << " bucket probes/get, "
                      << (rs_final.probe_misses / g) << " wasted probes/get, "
                      << ((rs_final.page_reads - rs_final.bucket_probes) / g)
                      << " extra pages/get inside the probed bucket"
                      << "  [gets=" << rs_final.gets
                      << " page_reads=" << rs_final.page_reads
                      << " probes=" << rs_final.bucket_probes
                      << " misses=" << rs_final.probe_misses << "]" << std::endl;
        }
        // Post-quiescence: full-population TRLMap sample + memory
        auto* trl = db.GetTRLMap();
        size_t empty = 0; uint64_t cands = 0, checked = 0;
        if (!skip_verify) {
            for (size_t ki = 0; ki < (size_t)live_keys; ki++) {
                auto v = trl->Get(keys[ki].data(), keys[ki].size());
                if (v.empty()) empty++;
                cands += v.size(); checked++;
            }
            std::cout << "  trlmap: " << checked << " keys, empty " << empty
                      << ", avg candidates " << (double)cands / (double)checked << std::endl;
        }
        // Structural integrity sweep (multithreaded): bitmap popcount must equal
        // continuation-boundary count in every chunk — airtight check that the
        // full resize/regeneration machinery left no damage under churn.
        if (!skip_verify) {
            uint64_t total_chunks = 0;
            for (const auto& ll : trl->GetLevelLayout()) total_chunks += ll.chunkCount;
            std::atomic<uint64_t> bad{0}, done{0};
            const int st = std::max(1, get_threads);
            std::cout << "  [" << elapsed() << " s] chunk structure sweep (" << total_chunks
                      << " chunks, " << st << " thread(s))..." << std::endl;
            std::vector<std::thread> sweepers2;
            for (int t = 0; t < st; t++) {
                sweepers2.emplace_back([&, t]() {
                    for (uint64_t c = (uint64_t)t; c < total_chunks; c += (uint64_t)st) {
                        auto cs = trl->GetChunkContinuationStats(c);
                        if (cs.entryCount != 0 || cs.nonEmptySlots != 0) {
                            if (!cs.continuationOnesMatchesNonEmptySlots) bad.fetch_add(1, std::memory_order_relaxed);
                        }
                        uint64_t d = done.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (d % 8192 == 0) {
                            std::cout << "  [" << elapsed() << " s] swept " << d << "/" << total_chunks << std::endl;
                        }
                    }
                });
            }
            for (auto& th : sweepers2) th.join();
            std::cout << "  chunk structure: " << total_chunks << " chunks, "
                      << bad.load() << " inconsistent" << std::endl;
            if (bad.load() != 0) {
                std::cout << "Churn test FAILED (chunk structure)" << std::endl;
                return 1;
            }
        }

        uint64_t entries = 0, chunk_count = 0;
        for (const auto& ll : trl->GetLevelLayout()) {
            entries += trl->GetLevelPackedEntryCount(ll.levelIdx);
            chunk_count += ll.chunkCount;
            const uint64_t lv_entries = trl->GetLevelPackedEntryCount(ll.levelIdx);
            const uint64_t lv_cap = trl->GetLevelEntriesCapacityBytes(ll.levelIdx);
            const uint64_t lv_used = (uint64_t)lv_entries * ll.bitsPerEntry / 8;
            std::cout << "  L" << ll.levelIdx << ": bsp " << (int)ll.cfg.bitSpacePower
                      << " la " << (int)ll.cfg.lookaheadBits
                      << " widths [" << (int)ll.minValueWidth << "," << (int)ll.maxValueWidth << "]"
                      << " bpe " << ll.bitsPerEntry
                      << " entries " << lv_entries
                      << " slots " << ll.slotCount
                      << " fill " << ((double)lv_entries / (double)ll.slotCount)
                      << " capB " << lv_cap
                      << " usedB " << lv_used
                      << " slack " << (lv_used ? (double)lv_cap / (double)lv_used : 0.0) << std::endl;
        }
        // PER ENTRY, always. The map holds one entry per PHYSICAL KV, so its cost tracks
        // the disk population; dividing by live keys multiplies everything by the LSM's
        // space amplification and invents overruns. See feedback: bits per entry, not key.
        uint64_t bpe_entries = 0;
        for (const auto& ll : trl->GetLevelLayout())
            bpe_entries += trl->GetLevelPackedEntryCount(ll.levelIdx);
        if (bpe_entries == 0) bpe_entries = live_keys ? live_keys : 1;
        // EXACT ledger (attached segments only). The old accounting summed
        // NOMINAL level ranges -- counting detached spare halves whose
        // segments are freed (the bottom spare alone ~2.5 b/e of phantom at
        // 100M) -- so historical TRLMap bpe figures are overstated by the
        // detached delta printed below.
        const auto mbk = trl->GetMemoryBreakdown();
        const double buffers_bpk = 8.0 * mbk.buffer_cap_bytes / (double)bpe_entries;
        const double tables_bpk =
            8.0 * (mbk.table_bytes + mbk.seg_slack_bytes + mbk.lock_bytes) /
            (double)bpe_entries;
        {
            const double phantom =
                8.0 * ((double)chunk_count - (double)(mbk.table_bytes / sizeof(axiom::Chunk))) *
                (sizeof(axiom::Chunk) + 1) / (double)bpe_entries;
            std::cout << "  memory-exact: buffers used "
                      << (8.0 * mbk.buffer_used_bytes / (double)bpe_entries)
                      << " cap " << buffers_bpk << " b/e (slack "
                      << (mbk.buffer_used_bytes
                              ? (double)mbk.buffer_cap_bytes / (double)mbk.buffer_used_bytes
                              : 0.0)
                      << "x); tables " << (8.0 * mbk.table_bytes / (double)bpe_entries)
                      << " + segslack " << (8.0 * mbk.seg_slack_bytes / (double)bpe_entries)
                      << " + locks " << (8.0 * mbk.lock_bytes / (double)bpe_entries)
                      << " b/e; PHANTOM detached (excluded, was counted) " << phantom
                      << " b/e" << std::endl;
            // WOULD LAZY SEGMENT MATERIALIZATION PAY, AND HOW OFTEN WOULD IT FIRE?
            // attached-useful is the segment count lazy allocation would never have made;
            // seg_frees is how many detaches happened, i.e. how many future EnsureSegment
            // calls would land on the WRITE path. rebuilds matters because every rebuild
            // currently re-materialises the whole skeleton via AllocChunkSegs.
            {
                const double seg_bytes = (double)mbk.seg_bytes;
                const uint64_t waste_segs =
                    mbk.attached_segs > mbk.useful_segs ? mbk.attached_segs - mbk.useful_segs : 0;
                std::cout << "  segments: attached " << mbk.attached_segs
                          << " useful " << mbk.useful_segs
                          << " empty " << waste_segs
                          << " (" << (8.0 * waste_segs * seg_bytes / (double)bpe_entries)
                          << " b/e reclaimable) | allocs " << mbk.seg_allocs
                          << " frees " << mbk.seg_frees
                          << " | rebuilds " << mbk.layout_rebuilds
                          << " release_calls " << mbk.release_calls
                          << " skipped_nonempty " << mbk.release_skipped << std::endl;
            }
            // Allocator-side truth: what Rinne actually committed for the
            // entry buffers vs what the map requested (class rounding + slab
            // fragmentation + ghost slabs), plus the handle-table arena.
            uint64_t rn_slab = 0, rn_slabs = 0, rn_hte = 0;
            rinne_footprint(&rn_slab, &rn_slabs, &rn_hte);
            std::cout << "  rinne-exact: slab committed "
                      << (8.0 * rn_slab / (double)bpe_entries)
                      << " b/e (" << rn_slabs << " slabs; map requested "
                      << buffers_bpk << " -> allocator overhead "
                      << (8.0 * rn_slab / (double)bpe_entries - buffers_bpk)
                      << " b/e); handle table " << (8.0 * rn_hte / (double)bpe_entries)
                      << " b/e" << std::endl;
        }
        {
            const char* nm[7] = {"resolve(TRLMap+metadata lock)", "fd-cache pin",
                                 "pread(syscall+device)", "TOTAL Get",
                                 "memtable probe prefix (~30 shared locks/get)",
                                 "  of which: global set-list mutex (flush_queue_mutex_)",
                                 "  of which: per-shard rw_lock_ probes"};
            // NOTE: these cumulative figures are dominated by the verification
            // SWEEPS (~43M of ~45M samples run with no writers), so they describe an
            // idle device. Use the per-window gseg deltas for anything about churn.
            std::cout << "  GET SEGMENTS (mean us / max us / count):" << std::endl;
            for (int i = 0; i < 7; i++) {
                auto g = db.GetSegment(i);
                if (!g.count) continue;
                std::cout << "    " << nm[i] << ": mean "
                          << (g.total_ns / (double)g.count / 1000.0) << "us  max "
                          << (g.max_ns / 1000.0) << "us  n=" << g.count << std::endl;
            }
            auto tot = db.GetSegment(3); auto rs = db.GetSegment(0);
            auto op = db.GetSegment(1);  auto pr = db.GetSegment(2);
            auto mm = db.GetSegment(4);
            if (tot.count) {
                const double t = tot.total_ns / (double)tot.count / 1000.0;
                const double acc = (mm.count ? mm.total_ns/(double)tot.count/1000.0 : 0)
                                 + (rs.count ? rs.total_ns/(double)tot.count/1000.0 : 0)
                                 + (op.count ? op.total_ns/(double)tot.count/1000.0 : 0)
                                 + (pr.count ? pr.total_ns/(double)tot.count/1000.0 : 0);
                std::cout << "    ACCOUNTED " << acc << "us of " << t
                          << "us  -> UNATTRIBUTED " << (t - acc) << "us/get" << std::endl;
            }
        }
        std::cout << "  TRLMap memory (per physical route ENTRY, " << bpe_entries << "): "
                  << buffers_bpk << " buffers + " << tables_bpk
                  << " chunk metadata = " << (buffers_bpk + tables_bpk)
                  << " bits/entry" << std::endl;
        // (whole-DB RSS decomposition was captured + printed post-drain, before
        // the verification sweeps — see the "=== RSS decomposition ===" block.)
        // Routing structures (RAM) vs whole-database (all on-disk files + routing
        // RAM), both bits/key, for the FPR-vs-bits/key sweep against RocksDB.
        {
            // buffers_bpk/tables_bpk are PER ENTRY (divided by
            // bpe_entries above) despite the _bpk names -- the memory-line fix
            // changed their denominator and this block kept converting as if
            // they were per-key, double-discounting every *_bpe it printed
            // (the reported bpe came out 8.60 when the true figure was 11.09,
            // and the bpk field printed the per-entry number). Sum directly for
            // per-entry; multiply by entries/live_keys for per-key.
            const double trlmap_bpe = buffers_bpk + tables_bpk;
            uint64_t disk_bytes = 0;
            for (const auto& ent : axiom::storage::fs::directory_iterator(data_dir)) {
                std::error_code ec2;
                if (ent.is_regular_file(ec2)) disk_bytes += ent.file_size(ec2);
            }
            // Whole-DB = total on-disk footprint (all files: SST data + .trl +
            // sidecar meta), symmetric with rocks' total-SST size.
            const double wholedb_bpk = 8.0 * (double)disk_bytes / (double)live_keys;
            // PER-ENTRY (per physical KV) is the index-weight metric: it factors
            // out the LSM space-amp (a compaction property, shared with rocks,
            // not index weight). bpe_entries == physical on-disk KVs, the same
            // denominator the memory line above uses.
            const double ent = std::max<uint64_t>(1, bpe_entries);
            const double trlmap_bpk = trlmap_bpe * ent / (double)live_keys;
            const double wholedb_bpe = 8.0 * (double)disk_bytes / ent;
            const uint64_t nt = neg_total.load();
            const double fpr_churn = nt ? 100.0 * (double)neg_routing_fp.load() / (double)nt : 0.0;
            const double mean_cand = nt ? (double)neg_cand_sum.load() / (double)nt : 0.0;
            std::cout << "  SWEEP target_query_fpr=" << governor_fpr
                      << " trlmap_bpe=" << trlmap_bpe
                      << " wholedb_bpe=" << wholedb_bpe
                      << " trlmap_bpk=" << trlmap_bpk
                      << " wholedb_bpk=" << wholedb_bpk
                      << " churn_query_fpr_pct=" << fpr_churn
                      << " churn_mean_false_candidates_per_neg=" << mean_cand
                      << " churn_negative_probes=" << nt << std::endl;
        }

        // Exact multiplicity invariant: one packed TRLMap entry per physical
        // KV copy. Identical predicates remain a multiset so deleting one KV
        // can retire one route without removing another key's coverage.
        bool invariant_ok = true;
        if (!skip_verify) {
            namespace fs = std::filesystem;
            uint64_t disk_kvs = 0;
            for (const auto& ent : fs::directory_iterator(data_dir)) {
                if (ent.path().extension() != ".vpmeta") continue;
                const std::string bid = ent.path().stem().string();
                std::vector<std::string> ssts;
                for (const auto& e2 : fs::directory_iterator(data_dir)) {
                    const std::string fn = e2.path().filename().string();
                    if (fn.size() > 4 && fn.rfind(bid + "-", 0) == 0 &&
                        e2.path().extension() == ".sst")
                        ssts.push_back(e2.path().string());
                }
                std::sort(ssts.begin(), ssts.end());
                if (ssts.empty()) continue;
                axiom::SortedRunReader rd;
                if (!rd.Open(ssts, ent.path().string())) continue;
                std::vector<uint8_t> k2, v2;
                while (rd.Next(k2, v2)) {
                    disk_kvs++;
                    if (!g_missing_keys.empty()) {
                        for (auto& mk : g_missing_keys) {
                            if (mk.second.size() == k2.size() &&
                                std::memcmp(mk.second.data(), k2.data(), k2.size()) == 0) {
                                std::cout << "  FORENSIC: missing key idx " << mk.first
                                          << " IS ON DISK in run " << bid
                                          << " (routing loss)" << std::endl;
                            }
                        }
                    }
                }
            }
            {
                std::lock_guard<std::mutex> fl(g_missing_keys_mu);
                std::cout << "  FORENSIC: " << g_missing_keys.size()
                          << " missing keys recorded; any not reported above are "
                             "ABSENT FROM DISK (write-path loss)" << std::endl;
                for (auto& mk : g_missing_keys)
                    std::cout << "  FORENSIC: missing idx " << mk.first << std::endl;
            }
            const double ratio = disk_kvs ? (double)entries / (double)disk_kvs : 0.0;
            invariant_ok = (entries == disk_kvs);
            std::cout << "  invariant: trlmap entries " << entries
                      << ", on-disk physical KVs " << disk_kvs
                      << ", entries/disk-KV " << ratio
                      << (entries > disk_kvs
                              ? "  <-- LEAK: entries without on-disk backing"
                              : entries < disk_kvs
                                    ? "  <-- MISSING ROUTES: physical KVs without entries"
                                    : "  (ok: every entry backed by a physical copy)")
                      << std::endl;
        }
        // The invariant is a FAIL condition: a run with ghost entries once
        // printed PASSED (misses/empty alone can't see them) while carrying a
        // doubled FPR from 1.67M unbacked routes.
        bool pass = (misses == 0 && empty == 0 && invariant_ok);
        std::cout << (pass ? "Churn test PASSED" : "Churn test FAILED") << " ("
                  << live_keys << " live keys)" << std::endl;
        return pass ? 0 : 1;
    }

    // Handle --test-tiered-db: end-to-end size-tiered database test.
    // Sustained Puts drive flushes into tier 0; the background compaction worker cascades
    // merges through the tiers; afterwards every key is verified through Database::Get,
    // negative probes must miss, and the TRLMap must have no false negatives.
    // ─── --test-memtable-order ───────────────────────────────────────────────
    //
    // Does a Get return the NEWEST value when one key lives in two memtables of the
    // SAME set? MemtableSet::SelectMemtable picks by WRITER THREAD (sticky per-thread
    // home shard, for rwlock cache locality), not by key. So thread A and thread B
    // writing the same key land in DIFFERENT memtables of the same set. Database::Get
    // then resolves the duplicate by REVERSE INDEX ORDER with no sequence-number
    // comparison (src/database.cpp, `for (auto it = memtables.rbegin(); ...) if
    // (memtable->Get(...)) return true;`), so whichever shard has the higher INDEX
    // wins -- not whichever write was newer.
    //
    // DETERMINISTIC BY CONSTRUCTION. Home shards are handed out by
    // `next_home.fetch_add(1)` in first-call order, so the thread that calls
    // SelectMemtable first owns shard 0. This test makes the thread that owns the
    // LOWER shard write SECOND. If Get scans high-index-first and returns the first
    // hit, it must return the FIRST (stale) write.
    //
    // Why the churn benchmark cannot see this: its readers only check `found`, never
    // compare the value.
    if (mode == "--test-memtable-order") {
        const std::string data_dir = "build/mtorder-data";
        std::filesystem::remove_all(data_dir);
        axiom::storage::fs::create_directories(data_dir);
        axiom::DatabaseConfig config;
        config.data_directory = data_dir;
        config.num_memtables = 8;              // repeated writer pairs exercise every shard
        config.max_memtable_size = 64 * 1024 * 1024;   // large: never rotate mid-test
        config.pages_before_flush = 16;
        config.chunk_num_pages = AxiomChunkPages();
        config.zstd_compression_level = 3;
        config.trlmap_bit_space_power = 20;
        config.num_flush_threads = 1;
        config.num_compaction_threads = 1;
        config.size_tiered = true;
        axiom::Database db(config);

        int failures = 0, tested = 0;
        const std::vector<uint8_t> expected_new_value(32, 'B');
        std::vector<std::vector<uint8_t>> contested_keys;
        contested_keys.reserve(64);
        // Two writer threads. `low` claims its home shard FIRST (so it gets the lower
        // index) but performs the SECOND write of each pair.
        for (int trial = 0; trial < 64; ++trial) {
            std::string ks = "orderkey-" + std::to_string(trial);
            const std::vector<uint8_t> key(ks.begin(), ks.end());
            const std::vector<uint8_t> v_old(32, 'A');   // written FIRST
            const std::vector<uint8_t> v_new(32, 'B');   // written SECOND -> must win
            std::atomic<int> phase{0};
            auto writer = [&](bool is_low, const std::vector<uint8_t>& val,
                              int claim_order, int write_order) {
                // Claim a home shard in a controlled order via a throwaway key.
                while (phase.load(std::memory_order_acquire) < claim_order) {
                    std::this_thread::yield();
                }
                std::string wk = "warm-" + std::to_string(trial) + (is_low ? "-l" : "-h");
                std::vector<uint8_t> warm(wk.begin(), wk.end());
                db.Put(warm.data(), warm.size(), val.data(), val.size());
                phase.fetch_add(1, std::memory_order_acq_rel);
                // Now do the ordered write of the CONTESTED key.
                while (phase.load(std::memory_order_acquire) < write_order) {
                    std::this_thread::yield();
                }
                db.Put(key.data(), key.size(), val.data(), val.size());
                phase.fetch_add(1, std::memory_order_acq_rel);
            };
            // claim order: low first (shard i), high second (shard i+1).
            // write order: high writes first (v_old), low writes second (v_new).
            std::thread tl(writer, true,  v_new, 0, 3);
            std::thread th(writer, false, v_old, 1, 2);
            tl.join(); th.join();

            std::vector<uint8_t> got;
            std::error_code ge;
            const bool found = db.Get(key.data(), key.size(), got, ge);
            ++tested;
            if (!found) {
                if (++failures <= 5) std::cout << "  trial " << trial << ": NOT FOUND\n";
            } else if (got != v_new) {
                if (++failures <= 5)
                    std::cout << "  trial " << trial << ": STALE -- got '"
                              << (got.empty() ? '?' : (char)got[0])
                              << "' expected 'B' (the later write)\n";
            }
            contested_keys.push_back(key);
        }

        // Exercise the flush merge's cross-shard duplicate path too. The same
        // keys now occupy two sorted snapshots; after ForceFlush only the
        // highest sequence may survive in the run.
        db.ForceFlush();
        int flushed_tested = 0;
        for (const auto& key : contested_keys) {
            std::vector<uint8_t> got;
            std::error_code ge;
            const bool found = db.Get(key.data(), key.size(), got, ge);
            ++flushed_tested;
            if (!found || got != expected_new_value) {
                if (++failures <= 5)
                    std::cout << "  post-flush key " << flushed_tested - 1
                              << ": " << (!found ? "NOT FOUND" : "STALE") << "\n";
            }
        }
        std::cout << "--test-memtable-order: " << tested
                  << " live and " << flushed_tested << " post-flush ordered pairs, "
                  << failures << " wrong-value reads -> "
                  << (failures ? "FAILED" : "PASSED") << std::endl;
        return failures ? 1 : 0;
    }

    if (mode == "--test-tiered-db") {
        const std::string data_dir = "build/tiered-data";
        bool clear_data = false;
        uint64_t seed = 42;
        int num_insertions = 200000;
        // K_t MUST MATCH DatabaseConfig's defaults (database.h): K_t is the id space, the
        // merge trigger, the run cap and the TRLMap level's value range all at once, and
        // the startup tier-count reconstruction inverts the id->tier mapping using it. A
        // test running a different K_t than the library validates a layout that does not
        // ship -- which is exactly what happened on 2026-07-26: these were left at 4 while
        // the library moved to 8, so a "PASSED" here said nothing about the shipped config.
        uint32_t k_l0 = 8;
        uint32_t k_general = 8;
        int bit_space_power = 14;
        int lookahead_bits = 8;
        size_t memtable_bytes = 512 * 1024;
        int neg_probes = 10000;
        int trl_sample = 0;  // 0 = sample every key
        int get_threads = 1;
        double widen_ratio = 0.5;
        double governor_fpr = 0.0;
        size_t compaction_poll_ms = 20;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            auto next_val = [&](const char* flag) -> long long {
                if (i + 1 >= argc) {
                    std::cerr << "Error: " << flag << " requires a value" << std::endl;
                    exit(1);
                }
                return std::stoll(argv[++i]);
            };
            if (arg == "--clear-data") clear_data = true;
            else if (arg == "--seed") seed = static_cast<uint64_t>(next_val("--seed"));
            else if (arg == "--num-insertions") num_insertions = static_cast<int>(next_val("--num-insertions"));
            else if (arg == "--k-l0") k_l0 = static_cast<uint32_t>(next_val("--k-l0"));
            else if (arg == "--k-general") k_general = static_cast<uint32_t>(next_val("--k-general"));
            else if (arg == "--bit-space-power") bit_space_power = static_cast<int>(next_val("--bit-space-power"));
            else if (arg == "--lookahead-bits") lookahead_bits = static_cast<int>(next_val("--lookahead-bits"));
            else if (arg == "--memtable-bytes") memtable_bytes = static_cast<size_t>(next_val("--memtable-bytes"));
            else if (arg == "--neg-probes") neg_probes = static_cast<int>(next_val("--neg-probes"));
            else if (arg == "--trl-sample") trl_sample = static_cast<int>(next_val("--trl-sample"));
            else if (arg == "--widen-ratio") {
                if (i + 1 >= argc) { std::cerr << "Error: --widen-ratio requires a value" << std::endl; return 1; }
                widen_ratio = std::stod(argv[++i]);
            }
            else if (arg == "--governor-fill") {
                if (i + 1 >= argc) { std::cerr << "Error: --governor-fill requires a value" << std::endl; return 1; }
                ++i;
                std::cerr << "--governor-fill is ignored: level fills follow from "
                             "--governor-fpr and level populations" << std::endl;
            }
            else if (arg == "--governor-fpr") {
                if (i + 1 >= argc) { std::cerr << "Error: --governor-fpr requires a value" << std::endl; return 1; }
                governor_fpr = std::stod(argv[++i]);
            }
            else if (arg == "--compaction-poll-ms") compaction_poll_ms = static_cast<size_t>(next_val("--compaction-poll-ms"));
            else if (arg == "--get-threads") get_threads = static_cast<int>(next_val("--get-threads"));
            else {
                std::cerr << "Unknown option for --test-tiered-db: " << arg << std::endl;
                return 1;
            }
        }
        if (clear_data) {
            std::error_code ec;
            if (axiom::storage::fs::exists(data_dir, ec)) std::filesystem::remove_all(data_dir, ec);
            axiom::storage::fs::create_directories(data_dir, ec);
            if (ec) {
                std::cerr << "Error: could not create data directory" << std::endl;
                return 1;
            }
            std::cout << "Cleared data directory: " << data_dir << std::endl;
        }

        std::cout << "=== Tiered DB Test ===" << std::endl;
        std::cout << "seed: " << seed << ", insertions: " << num_insertions
                  << ", K_L0: " << k_l0 << ", K_general: " << k_general
                  << ", bsp: " << bit_space_power << ", la: " << lookahead_bits
                  << ", memtable: " << memtable_bytes << " B"
                  << ", governor FPR: " << governor_fpr << std::endl;

        axiom::DatabaseConfig config;
        config.data_directory = data_dir;
        config.num_memtables = 2;
        config.max_memtable_size = memtable_bytes;
        config.pages_before_flush = 16;
        config.chunk_num_pages = AxiomChunkPages();
        config.zstd_compression_level = 3;
        config.num_flush_threads = 1;
        config.num_compaction_threads = 1;
        config.size_tiered = true;
        config.k_l0 = k_l0;
        config.k_general = k_general;
        config.trlmap_bit_space_power = bit_space_power;
        config.trlmap_lookahead_bits = lookahead_bits;
        config.trlmap_widen_fill_ratio = widen_ratio;
        config.trlmap_governor_fpr = governor_fpr;
        config.trlmap_widen_poll_ms = 50;
        config.compaction_poll_ms = compaction_poll_ms;
        config.verbose_tiering = true;

        std::mt19937_64 rng(seed);
        std::uniform_int_distribution<int> valueLenDist(16, 128);
        std::uniform_int_distribution<uint32_t> byteDist(0, 255);

        const int key_len = 24;
        auto make_key = [&](uint64_t counter, std::mt19937_64& r) {
            std::vector<uint8_t> key(key_len);
            for (int j = 0; j < key_len - 8; j++) key[j] = static_cast<uint8_t>(byteDist(r));
            // Unique suffix; random prefix keeps 2-byte fence prefixes spread.
            for (int j = 0; j < 8; j++) key[key_len - 8 + j] = static_cast<uint8_t>(counter >> (8 * (7 - j)));
            return key;
        };

        axiom::Database db(config);
        std::unordered_map<std::string, std::vector<uint8_t>> reference;
        std::set<std::string> overwritten;       // keys that were put more than once
        std::vector<std::string> inserted_keys;  // for picking overwrite targets
        inserted_keys.reserve(static_cast<size_t>(num_insertions));

        auto t0 = std::chrono::steady_clock::now();
        auto elapsed_s = [&t0]() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0).count() / 1000.0;
        };
        for (int i = 0; i < num_insertions; i++) {
            std::vector<uint8_t> key;
            bool is_overwrite = false;
            if (i > 0 && i % 10 == 9) {
                // Every 10th put overwrites an existing key (exercises cross-run dedup).
                is_overwrite = true;
                std::uniform_int_distribution<size_t> pick(0, inserted_keys.size() - 1);
                const std::string& k = inserted_keys[pick(rng)];
                key.assign(k.begin(), k.end());
            } else {
                key = make_key(static_cast<uint64_t>(i), rng);
                inserted_keys.emplace_back(key.begin(), key.end());
            }
            int value_len = valueLenDist(rng);
            std::vector<uint8_t> value(static_cast<size_t>(value_len));
            for (int j = 0; j < value_len; j++) value[static_cast<size_t>(j)] = static_cast<uint8_t>(byteDist(rng));
            std::error_code err = db.Put(key.data(), key.size(), value.data(), value.size());
            if (err) {
                std::cerr << "Put failed at i=" << i << ": " << err.message() << std::endl;
                return 1;
            }
            std::string kstr(key.begin(), key.end());
            if (is_overwrite) overwritten.insert(kstr);
            reference[std::move(kstr)] = std::move(value);
            if ((i + 1) % 50000 == 0) {
                std::cout << "  [" << elapsed_s() << " s] put " << (i + 1) << "/" << num_insertions << std::endl;
            }
        }
        std::cout << "  [" << elapsed_s() << " s] ForceFlush..." << std::endl;
        db.ForceFlush();

        // Wait for the compaction worker to drain every tier below its trigger.
        std::cout << "  [" << elapsed_s() << " s] waiting for compaction quiescence..." << std::endl;
        {
            int stable = 0;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(300);
            auto next_report = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (stable < 5) {
                if (std::chrono::steady_clock::now() > deadline) {
                    std::cerr << "Tiered DB test FAILED: compaction did not quiesce within 300 s" << std::endl;
                    return 1;
                }
                if (std::chrono::steady_clock::now() > next_report) {
                    next_report = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    std::cout << "  [" << elapsed_s() << " s] waiting; runs/tier:";
                    auto* a = db.GetBucketIdAllocator();
                    for (size_t t = 0; t < a->NumTiers(); ++t)
                        std::cout << " " << a->GetCompleteRunsInTier(static_cast<uint32_t>(t)).size();
                    std::cout << " (flush queue " << db.GetFlushQueueSize() << ")" << std::endl;
                }
                if (db.GetFlushQueueSize() == 0 && db.CompactionQuiescent() &&
                    db.GetTRLMap()->GovernorSettled()) stable++;
                else stable = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        auto t1 = std::chrono::steady_clock::now();
        std::cout << "Insert+flush+compact wall time: "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count() / 1000.0
                  << " s" << std::endl;

        // Tier occupancy after settling.
        auto* alloc = db.GetBucketIdAllocator();
        size_t total_runs = 0;
        for (size_t t = 0; t < alloc->NumTiers(); ++t) {
            auto runs = alloc->GetCompleteRunsInTier(static_cast<uint32_t>(t));
            total_runs += runs.size();
            std::cout << "  tier " << t << ": " << runs.size() << " run(s):";
            for (const auto& r : runs) std::cout << " bucket-" << r.id << "[" << r.min_seq << "," << r.max_seq << "]";
            std::cout << std::endl;
        }
        const uint32_t trigger0 = k_l0, triggerN = k_general;
        bool tiers_below_trigger = true;
        for (size_t t = 0; t < alloc->NumTiers(); ++t) {
            uint32_t k = (t == 0) ? trigger0 : triggerN;
            if (alloc->GetCompleteRunsInTier(static_cast<uint32_t>(t)).size() >= k) tiers_below_trigger = false;
        }
        if (!tiers_below_trigger) {
            std::cerr << "Tiered DB test FAILED: a tier still holds >= K runs after quiescence" << std::endl;
            return 1;
        }
        std::cout << "  total runs: " << total_runs << std::endl;

        // TRLMap level layout (registry widths show regeneration state).
        auto* trl = db.GetTRLMap();
        int field_k_target = 1;
        if (config.trlmap_governor_fpr > 0.0 &&
            trl->GetDistinctHashEstimate() != 0) {
            field_k_target = static_cast<int>(trl->ContractKeffForLevel(
                0, trl->GetLevelPackedEntryCount(0), {}, false));
        } else {
            // Fixed-first mode: K is inherited from the unified existing map,
            // not derived from an inactive FPR optimizer.
            for (const auto& ll : trl->GetLevelLayout()) {
                field_k_target = std::max(
                    field_k_target,
                    static_cast<int>(ll.cfg.bitSpacePower) +
                        static_cast<int>(ll.cfg.lookaheadBits));
            }
        }
        bool field_k_uniform = true;
        for (const auto& ll : trl->GetLevelLayout()) {
            const uint64_t level_n = trl->GetLevelPackedEntryCount(ll.levelIdx);
            const int field_k = static_cast<int>(ll.cfg.bitSpacePower) +
                                static_cast<int>(ll.cfg.lookaheadBits);
            std::cout << "  trl level " << ll.levelIdx << ": bsp " << static_cast<int>(ll.cfg.bitSpacePower)
                      << ", la " << static_cast<int>(ll.cfg.lookaheadBits)
                      << ", K " << field_k << " (global target " << field_k_target << ")"
                      << ", values [" << ll.cfg.valueMin << "," << ll.cfg.valueMax << "]"
                      << ", widths [" << static_cast<int>(ll.minValueWidth) << "," << static_cast<int>(ll.maxValueWidth) << "]"
                      << std::endl;
            if (level_n != 0 && field_k != field_k_target) field_k_uniform = false;
        }
        if (!field_k_uniform)
            std::cerr << "Tiered DB test FAILED: nonempty levels do not share global field K="
                      << field_k_target << std::endl;

        // Positive verification: every key returns its newest value.
        // Sharded across --get-threads for parallel-read validation/throughput.
        std::cout << "  [" << elapsed_s() << " s] verifying " << reference.size()
                  << " keys via Database::Get (" << get_threads << " thread(s))..." << std::endl;
        std::vector<std::pair<const std::string*, const std::vector<uint8_t>*>> ref_flat;
        ref_flat.reserve(reference.size());
        for (const auto& [k, v] : reference) ref_flat.push_back({&k, &v});
        std::atomic<size_t> missing_a{0}, mismatched_a{0}, verified_a{0}, checked_a{0};
        std::mutex missing_mu;
        std::vector<std::string> missing_keys;
        std::atomic<bool> get_error{false};
        const int gt = std::max(1, get_threads);
        {
            std::vector<std::thread> workers;
            for (int t = 0; t < gt; t++) {
                workers.emplace_back([&, t]() {
                    std::vector<uint8_t> got;
                    for (size_t i = static_cast<size_t>(t); i < ref_flat.size(); i += static_cast<size_t>(gt)) {
                        const std::string& k = *ref_flat[i].first;
                        const std::vector<uint8_t>& v = *ref_flat[i].second;
                        std::error_code gerr;
                        bool found = db.Get(reinterpret_cast<const uint8_t*>(k.data()), k.size(), got, gerr);
                        if (gerr) {
                            std::cerr << "Get error: " << gerr.message() << std::endl;
                            get_error.store(true);
                            return;
                        }
                        if (!found) {
                            missing_a.fetch_add(1);
                            {
                                std::lock_guard<std::mutex> ml(missing_mu);
                                if (missing_keys.size() < 2000) missing_keys.push_back(k);
                            }
                        } else if (got != v) {
                            if (mismatched_a.fetch_add(1) < 5) std::cerr << "  MISMATCH value (got " << got.size() << " B, want " << v.size() << " B)" << std::endl;
                        } else {
                            verified_a.fetch_add(1, std::memory_order_relaxed);
                        }
                        size_t c = checked_a.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (c % 50000 == 0) {
                            std::cout << "  [" << elapsed_s() << " s] verified " << c << "/"
                                      << ref_flat.size() << " (missing " << missing_a.load()
                                      << ", mismatched " << mismatched_a.load() << ")" << std::endl;
                        }
                    }
                });
            }
            for (auto& w : workers) w.join();
        }
        if (get_error.load()) return 1;
        size_t missing = missing_a.load(), mismatched = mismatched_a.load(), verified = verified_a.load();
        std::cout << "  verified: " << verified << ", missing: " << missing << ", mismatched: " << mismatched << std::endl;
        // Forensics for missing keys: where do their candidate pages sit relative
        // to the sstable rollover boundary (page index mod PAGES_PER_SSTABLE)?
        if (!missing_keys.empty()) {
            std::map<size_t, size_t> mod_histogram;  // distance to sst boundary -> count
            for (size_t mi = 0; mi < std::min<size_t>(missing_keys.size(), 60); mi++) {
                const auto& k = missing_keys[mi];
                uint64_t idx = 0;
                for (size_t j = k.size() - 8; j < k.size(); j++) idx = (idx << 8) | static_cast<uint8_t>(k[j]);
                auto vals = trl->Get(reinterpret_cast<const uint8_t*>(k.data()), k.size());
                std::vector<uint8_t> kv(k.begin(), k.end());
                std::ostringstream hex;
                hex << std::hex << std::setfill('0');
                for (uint8_t b : kv) hex << std::setw(2) << static_cast<unsigned>(b);
                std::cout << "  MISSING idx " << idx << " key " << hex.str() << ":";
                for (uint16_t v : vals) {
                    const std::string bid = axiom::BucketIdAllocator::BucketIdToString(v);
                    const size_t live = db.DebugCandidatePage(bid, kv);
                    axiom::BucketMetadata md;
                    std::error_code lec = md.load_from_disk(config.data_directory, bid);
                    const size_t disk = lec ? SIZE_MAX : md.find_candidate_page(kv);
                    std::cout << " [" << bid << " live=" << static_cast<long long>(live == SIZE_MAX ? -1 : (long long)live)
                              << " disk=" << static_cast<long long>(disk == SIZE_MAX ? -1 : (long long)disk) << "]";
                }
                std::cout << std::endl;
            }
            // Candidate-page positions via bucket metadata (probe through Database's map
            // is private; use recency + fence search on each candidate's metadata via Get
            // path is what failed — report page mod from the TRLMap candidate bucket's
            // metadata by re-deriving with find_candidate_page on a fresh load).
            for (size_t i = 0; i < std::min<size_t>(missing_keys.size(), 40); i++) {
                const auto& k = missing_keys[i];
                std::vector<uint8_t> kv(k.begin(), k.end());
                auto vals = trl->Get(reinterpret_cast<const uint8_t*>(k.data()), k.size());
                for (uint16_t v : vals) {
                    axiom::BucketMetadata md;
                    std::error_code lec = md.load_from_disk(config.data_directory,
                                                            axiom::BucketIdAllocator::BucketIdToString(v));
                    if (lec) continue;
                    size_t cand = md.find_candidate_page(kv);
                    if (cand == SIZE_MAX) { std::cout << "  missing idx-slot: bucket-" << v << " cand=NONE" << std::endl; continue; }
                    std::cout << "  missing: bucket-" << v << " cand-page " << cand
                              << " mod16384 " << (cand % 16384) << std::endl;
                    mod_histogram[cand % 16384]++;
                }
            }
            std::cout << "  missing-key page-mod histogram:";
            for (auto& [m, c] : mod_histogram) std::cout << " " << m << ":" << c;
            std::cout << std::endl;
        }

        {
            const auto rs = db.GetReadStats();
            const double g = static_cast<double>(std::max<uint64_t>(1, rs.gets));
            std::cout << "  read stats: " << rs.gets << " gets, "
                      << (rs.bucket_probes / g) << " probes/get, "
                      << (rs.probe_misses / g) << " misses/get, "
                      << (rs.page_reads / g) << " page reads/get ("
                      << rs.page_reads << " total page reads)" << std::endl;
        }

        // Negative probes: never-inserted keys must miss.
        std::cout << "  [" << elapsed_s() << " s] negative probes (" << neg_probes << ")..." << std::endl;
        size_t false_hits = 0;
        for (int i = 0; i < neg_probes; i++) {
            std::vector<uint8_t> key(key_len);
            for (int j = 0; j < key_len; j++) key[static_cast<size_t>(j)] = static_cast<uint8_t>(byteDist(rng));
            if (reference.count(std::string(key.begin(), key.end()))) continue;
            std::vector<uint8_t> got;
            std::error_code gerr;
            if (db.Get(key.data(), key.size(), got, gerr)) false_hits++;
        }
        std::cout << "  negative probes: " << neg_probes << ", false hits: " << false_hits << std::endl;

        // Structural integrity sweep: every non-empty slot must contribute exactly one
        // continuation=1 boundary entry (see ChunkContinuationStats).
        {
            std::cout << "  [" << elapsed_s() << " s] chunk structure sweep..." << std::endl;
            size_t bad_chunks = 0, checked_chunks = 0;
            for (const auto& cs : trl->GetAllChunksContinuationStats()) {
                if (cs.entryCount == 0 && cs.nonEmptySlots == 0) continue;
                checked_chunks++;
                if (!cs.continuationOnesMatchesNonEmptySlots) {
                    bad_chunks++;
                    if (bad_chunks <= 5) {
                        std::cerr << "  CHUNK STRUCTURE BAD: chunk " << cs.chunkIdx
                                  << " entries " << cs.entryCount
                                  << " nonEmptySlots " << cs.nonEmptySlots
                                  << " contOnes " << cs.continuationOnes << std::endl;
                    }
                }
            }
            std::cout << "  chunk structure: " << checked_chunks << " non-empty chunks, "
                      << bad_chunks << " inconsistent" << std::endl;
        }

        // Memory: packed-entry bits/key (capacity = allocated entry buffers) and
        // chunk-table overhead (bitmap + struct per chunk), separately — the
        // latter is transient headroom that amortizes as tiers fill.
        {
            uint64_t total_entries = 0;
            uint64_t total_chunks_est = 0;
            for (const auto& ll : trl->GetLevelLayout()) {
                total_entries += trl->GetLevelPackedEntryCount(ll.levelIdx);
                total_chunks_est += ll.chunkCount;
            }
            const uint64_t cap_bytes = trl->GetTotalEntriesCapacityBytes();
            const uint64_t chunk_bytes = total_chunks_est * (axiom::kTrlChunkBitmapBytes + 48);
            if (total_entries > 0) {
                std::cout << "  trlmap memory: " << total_entries << " entries, "
                          << cap_bytes << " B entry buffers ("
                          << (8.0 * static_cast<double>(cap_bytes) / static_cast<double>(total_entries))
                          << " bits/ENTRY), ~" << chunk_bytes << " B chunk tables ("
                          << (8.0 * static_cast<double>(chunk_bytes) / static_cast<double>(total_entries))
                          << " bits/ENTRY)" << std::endl;
            }
        }

        // Fence/metadata footprint + exact chunk-table bytes + allocator accounting.
        {
            const auto fm = db.GetFenceMemory();
            // PER ENTRY: one entry per physical KV. reference.size() is LIVE keys, which
            // differs by space amplification.
            double keys = 0.0;
            for (const auto& ll : trl->GetLevelLayout())
                keys += static_cast<double>(trl->GetLevelPackedEntryCount(ll.levelIdx));
            if (keys <= 0.0) keys = static_cast<double>(reference.size());
            std::cout << "  fence memory: " << fm.total << " B over " << fm.buckets
                      << " buckets (" << (8.0 * fm.total / keys) << " bits/ENTRY): "
                      << "encoded-seps " << fm.compressed_chunk_seps
                      << " (restart " << fm.restart_chunk_seps << "/"
                      << fm.restart_chunks << " chunks, legacy "
                      << fm.legacy_chunk_seps << "/" << fm.legacy_chunks
                      << " chunks)"
                      << ", inter-seps " << fm.inter_chunk_seps
                      << ", fence-raw " << fm.fence_pointers_raw
                      << ", bitmaps " << fm.valid_bitmaps
                      << ", chunk-structs " << fm.chunk_structs
                      << ", sst-ids " << fm.sstable_ids << std::endl;
            uint64_t chunk_count = 0;
            for (const auto& ll : trl->GetLevelLayout()) chunk_count += ll.chunkCount;
            const uint64_t chunk_table_bytes = chunk_count * (sizeof(axiom::Chunk) + 1);  // +1: lock byte
            std::cout << "  trlmap chunk tables (exact): " << chunk_count << " chunks x ("
                      << sizeof(axiom::Chunk) << "+1) B = " << chunk_table_bytes << " B ("
                      << (8.0 * chunk_table_bytes / keys) << " bits/ENTRY)" << std::endl;
            axiom::storage::ifstream status("/proc/self/status");
            std::string line;
            while (std::getline(status, line)) {
                if (line.rfind("VmRSS", 0) == 0) {
                    std::cout << "  process " << line
                              << "  (CONTAMINATED: includes the test's own reference map)" << std::endl;
                    break;
                }
            }
            std::cerr << "--- rinne pool stats ---" << std::endl;
            rinne_dump_pool_stats();
        }

        // TRLMap no-false-negative check + candidate-count stats on a key sample.
        std::cout << "  [" << elapsed_s() << " s] trlmap sample (" << trl_sample << ")..." << std::endl;
        size_t trl_checked = 0, trl_empty = 0, trl_empty_overwritten = 0;
        uint64_t trl_candidates = 0;
        for (const auto& [k, v] : reference) {
            if (trl_sample > 0 && static_cast<int>(trl_checked) >= trl_sample) break;
            auto vals = trl->Get(reinterpret_cast<const uint8_t*>(k.data()), k.size());
            if (vals.empty()) {
                trl_empty++;
                if (overwritten.count(k)) trl_empty_overwritten++;
                if (trl_empty <= 5) {
                    uint64_t idx = 0;
                    for (size_t j = k.size() - 8; j < k.size(); j++)
                        idx = (idx << 8) | static_cast<uint8_t>(k[j]);
                    std::cerr << "  TRL EMPTY key idx " << idx
                              << (overwritten.count(k) ? " (overwritten)" : " (fresh)") << std::endl;
                }
            }
            trl_candidates += vals.size();
            trl_checked++;
        }
        std::cout << "  trlmap sample: " << trl_checked << " keys, empty results: " << trl_empty
                  << " (" << trl_empty_overwritten << " overwritten)"
                  << ", avg candidates: "
                  << (trl_checked ? static_cast<double>(trl_candidates) / static_cast<double>(trl_checked) : 0.0)
                  << std::endl;

        // Persistence is part of the tiered invariant, not a separate legacy
        // single-level feature: close, rebuild the multi-level map exclusively
        // from committed per-SST .trl witnesses, and verify the entire logical
        // keyspace again.  Compaction itself never invokes this replay path.
        size_t reopen_missing = 0, reopen_mismatched = 0;
        db.Shutdown();
        {
            std::cout << "  [" << elapsed_s()
                      << " s] reopening and verifying .trl recovery..." << std::endl;
            axiom::Database reopened(config);
            std::vector<uint8_t> got;
            for (const auto& [k, expected] : reference) {
                std::error_code gerr;
                if (!reopened.Get(reinterpret_cast<const uint8_t*>(k.data()),
                                  k.size(), got, gerr)) {
                    ++reopen_missing;
                } else if (got != expected) {
                    ++reopen_mismatched;
                }
            }
            const auto rs = reopened.GetReadStats();
            const double gets = static_cast<double>(std::max<uint64_t>(1, rs.gets));
            std::cout << "  reopen verified: "
                      << (reference.size() - reopen_missing - reopen_mismatched)
                      << ", missing: " << reopen_missing
                      << ", mismatched: " << reopen_mismatched
                      << ", probes/get: " << (rs.bucket_probes / gets)
                      << ", pages/get: " << (rs.page_reads / gets) << std::endl;
            reopened.Shutdown();
        }

        bool pass = (missing == 0 && mismatched == 0 && false_hits == 0 &&
                     trl_empty == 0 && reopen_missing == 0 &&
                     reopen_mismatched == 0 && field_k_uniform);
        if (pass) {
            std::cout << "Tiered DB test PASSED (" << reference.size() << " keys, " << total_runs
                      << " runs across " << alloc->NumTiers() << " tiers)." << std::endl;
            return 0;
        }
        std::cerr << "Tiered DB test FAILED" << std::endl;
        return 1;
    }

    // Handle --test-compaction
    if (mode == "--test-compaction") {
        const std::string data_dir = "build/test-data";
        bool clear_data = false;
        uint64_t seed = 42;
        int num_insertions = 100000;
        int bit_space_power = 20;
        int value_bits = 6;
        int lookahead_bits = 3;
        int min_key_len = 24;
        int max_key_len = 40;
        int min_value_len = 16;
        int max_value_len = 256;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            if (arg == "--clear-data") {
                clear_data = true;
            } else if (arg == "--num-insertions" || arg == "--insertions" || arg == "-n") {
                if (i + 1 >= argc) { std::cerr << "Error: " << arg << " requires a value" << std::endl; return 1; }
                num_insertions = std::atoi(argv[++i]);
                if (num_insertions < 1) { std::cerr << "Error: insertions must be >= 1" << std::endl; return 1; }
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) { std::cerr << "Error: --seed requires a value" << std::endl; return 1; }
                seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            } else if (arg == "--bit-space-power") {
                if (i + 1 >= argc) { std::cerr << "Error: --bit-space-power requires a value" << std::endl; return 1; }
                bit_space_power = std::atoi(argv[++i]);
                if (bit_space_power < 1 || bit_space_power > 63) { std::cerr << "Error: bit-space-power must be in [1,63]" << std::endl; return 1; }
            } else if (arg == "--value-bits") {
                if (i + 1 >= argc) { std::cerr << "Error: --value-bits requires a value" << std::endl; return 1; }
                value_bits = std::atoi(argv[++i]);
                if (value_bits < 1 || value_bits > 16) { std::cerr << "Error: value-bits must be in [1,16]" << std::endl; return 1; }
            } else if (arg == "--lookahead-bits") {
                if (i + 1 >= argc) { std::cerr << "Error: --lookahead-bits requires a value" << std::endl; return 1; }
                lookahead_bits = std::atoi(argv[++i]);
                if (lookahead_bits < 1 || lookahead_bits > 255) { std::cerr << "Error: lookahead-bits must be in [1,255]" << std::endl; return 1; }
            } else if (arg == "--min-key-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --min-key-len requires a value" << std::endl; return 1; }
                min_key_len = std::atoi(argv[++i]);
            } else if (arg == "--max-key-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --max-key-len requires a value" << std::endl; return 1; }
                max_key_len = std::atoi(argv[++i]);
            } else if (arg == "--min-value-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --min-value-len requires a value" << std::endl; return 1; }
                min_value_len = std::atoi(argv[++i]);
            } else if (arg == "--max-value-len") {
                if (i + 1 >= argc) { std::cerr << "Error: --max-value-len requires a value" << std::endl; return 1; }
                max_value_len = std::atoi(argv[++i]);
            } else {
                std::cerr << "Error: Unknown argument '" << arg << "'" << std::endl;
                return 1;
            }
        }
        if (min_key_len > max_key_len) { std::cerr << "Error: min-key-len must be <= max-key-len" << std::endl; return 1; }
        if (min_value_len > max_value_len) { std::cerr << "Error: min-value-len must be <= max-value-len" << std::endl; return 1; }
        if (clear_data) {
            std::error_code ec;
            if (axiom::storage::fs::exists(data_dir, ec)) {
                std::filesystem::remove_all(data_dir, ec);
            }
            axiom::storage::fs::create_directories(data_dir, ec);
            if (ec) {
                std::cerr << "Error: could not create data directory" << std::endl;
                return 1;
            }
            std::cout << "Cleared data directory: " << data_dir << std::endl;
        }
        std::cout << "=== Compaction Test ===" << std::endl;
        std::cout << "Data directory: " << data_dir << ", seed: " << seed << ", insertions: " << num_insertions
                  << ", bit-space-power: " << bit_space_power << ", value-bits: " << value_bits << ", lookahead-bits: " << lookahead_bits
                  << ", key len: [" << min_key_len << "," << max_key_len << "], value len: [" << min_value_len << "," << max_value_len << "]" << std::endl;

        axiom::DatabaseConfig config;
        config.data_directory = data_dir;
        config.num_memtables = 4;
        config.max_memtable_size = 64 * 1024 * 1024;
        config.pages_before_flush = 16;
        config.chunk_num_pages = AxiomChunkPages();
        config.zstd_compression_level = 3;
        config.num_flush_threads = 1;
        config.trlmap_bit_space_power = bit_space_power;
        config.trlmap_lookahead_bits = lookahead_bits;
        config.trlmap_value_bits = value_bits;

        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> keyLenDist(min_key_len, max_key_len);
        std::uniform_int_distribution<int> valueLenDist(min_value_len, max_value_len);
        std::uniform_int_distribution<uint8_t> byteDist(0, 255);

        using KV = std::pair<std::vector<uint8_t>, std::vector<uint8_t>>;
        std::map<std::vector<uint8_t>, std::vector<uint8_t>> ref1;  // run 1 reference (max-seq per key)
        std::map<std::vector<uint8_t>, std::vector<uint8_t>> ref2;  // run 2 reference (max-seq per key)

        axiom::Database db(config);
        int batch1_size = num_insertions / 2;
        if (batch1_size < 1) batch1_size = 1;

        for (int i = 0; i < batch1_size; i++) {
            int key_len = keyLenDist(rng);
            std::vector<uint8_t> key(key_len);
            for (int j = 0; j < key_len; j++) key[j] = byteDist(rng);
            int value_len = valueLenDist(rng);
            std::vector<uint8_t> value(value_len);
            for (int j = 0; j < value_len; j++) value[j] = byteDist(rng);
            std::error_code err = db.Put(key.data(), key.size(), value.data(), value.size());
            if (err) {
                std::cerr << "Put failed at i=" << i << std::endl;
                return 1;
            }
            ref1[key] = value;
        }
        std::cout << "ForceFlush (run 1)..." << std::endl;
        db.ForceFlush();

        for (int i = batch1_size; i < num_insertions; i++) {
            int key_len = keyLenDist(rng);
            std::vector<uint8_t> key(key_len);
            for (int j = 0; j < key_len; j++) key[j] = byteDist(rng);
            int value_len = valueLenDist(rng);
            std::vector<uint8_t> value(value_len);
            for (int j = 0; j < value_len; j++) value[j] = byteDist(rng);
            std::error_code err = db.Put(key.data(), key.size(), value.data(), value.size());
            if (err) {
                std::cerr << "Put failed at i=" << i << std::endl;
                return 1;
            }
            ref2[key] = value;
        }
        std::cout << "ForceFlush (run 2)..." << std::endl;
        db.ForceFlush();
        std::vector<std::string> buckets = db.GetBucketsByRecency();
        if (buckets.size() < 2) {
            std::cerr << "Compaction test FAILED: expected at least 2 runs, got " << buckets.size() << std::endl;
            return 1;
        }
        std::string newer_bucket = buckets[0];
        std::string older_bucket = buckets[1];
        std::vector<std::string> input_bucket_ids = { older_bucket, newer_bucket };

        std::map<std::vector<uint8_t>, std::vector<uint8_t>> merged_ref;
        for (const auto& [k, v] : ref1) merged_ref[k] = v;
        size_t keys_in_both = 0;
        for (const auto& [k, v] : ref2) {
            if (ref1.count(k)) keys_in_both++;
            merged_ref[k] = v;
        }
        if (keys_in_both > 0) {
            std::cout << "Reference: " << keys_in_both << " key(s) in both runs (deduped to second run)." << std::endl;
        } else {
            std::cout << "Reference: no keys in both runs (no dedupe)." << std::endl;
        }
        std::vector<KV> reference;
        reference.reserve(merged_ref.size());
        for (auto& [k, v] : merged_ref)
            reference.push_back({k, v});
        std::sort(reference.begin(), reference.end(), [](const KV& a, const KV& b) { return a.first < b.first; });

        axiom::BucketIdAllocator* alloc = db.GetBucketIdAllocator();
        if (!alloc) {
            std::cerr << "Compaction test FAILED: no bucket ID allocator" << std::endl;
            return 1;
        }

        std::error_code comp_error;
        auto meta_opt = axiom::CompactRuns(data_dir, input_bucket_ids, alloc,
            config.pages_before_flush, config.chunk_num_pages,
            config.zstd_compression_level, config.align_small_records,
            db.GetTRLMap(), comp_error);
        if (!meta_opt) {
            std::cerr << "Compaction test FAILED: CompactRuns failed: " << comp_error.message() << std::endl;
            return 1;
        }
        const std::string output_bucket_id = meta_opt->bucket_id;
        db.Shutdown();
        std::cout << "Compacted to run " << output_bucket_id << " (" << meta_opt->sstable_ids.size() << " sst(s))." << std::endl;

        std::vector<std::pair<uint64_t, std::string>> compacted_ssts;
        std::error_code ec;
        std::string data_dir_abs = std::filesystem::absolute(data_dir).string();
        std::cerr << "[compaction-test] listing directory " << data_dir_abs << " (output_bucket_id=" << output_bucket_id << ")" << std::endl;
        for (const auto& entry : axiom::storage::fs::directory_iterator(data_dir_abs, ec)) {
            if (ec) {
                std::cerr << "[compaction-test] directory_iterator error: " << ec.message() << std::endl;
                break;
            }
            if (!entry.is_regular_file()) continue;
            std::string name = entry.path().filename().string();
            if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sst") != 0) continue;
            size_t last_dash = name.rfind('-');
            if (last_dash == std::string::npos) continue;
            std::string bid = name.substr(0, last_dash);
            if (bid != output_bucket_id) continue;
            // Hex ID is between last dash and ".sst" (4 chars)
            size_t hex_len = name.size() - (last_dash + 1) - 4;
            if (hex_len == 0) continue;
            std::string hex_id = name.substr(last_dash + 1, hex_len);
            uint64_t id = 0;
            try { id = std::stoull(hex_id, nullptr, 16); } catch (...) { continue; }
            compacted_ssts.push_back({id, entry.path().string()});
        }
        std::sort(compacted_ssts.begin(), compacted_ssts.end(),
            [](const std::pair<uint64_t, std::string>& a, const std::pair<uint64_t, std::string>& b) {
                return a.first < b.first;
            });
        std::vector<std::string> sst_paths;
        for (const auto& p : compacted_ssts) sst_paths.push_back(p.second);
        std::string vpmeta_path = data_dir_abs + "/" + output_bucket_id + ".vpmeta";
        std::cerr << "[compaction-test] data_dir_abs=" << data_dir_abs << ", sst_paths.size()=" << sst_paths.size() << ", vpmeta_path=" << vpmeta_path << std::endl;
        for (size_t i = 0; i < sst_paths.size(); i++)
            std::cerr << "[compaction-test] sst_paths[" << i << "]=" << sst_paths[i]
                      << " exists=" << axiom::storage::fs::exists(sst_paths[i]) << std::endl;
        std::cerr << "[compaction-test] vpmeta exists=" << axiom::storage::fs::exists(vpmeta_path) << std::endl;
        axiom::SortedRunReader reader;
        if (!reader.Open(sst_paths, vpmeta_path)) {
            std::cerr << "Compaction test FAILED: could not open compacted run" << std::endl;
            return 1;
        }
        size_t ref_index = 0;
        std::vector<uint8_t> key, value;
        while (reader.Next(key, value)) {
            if (ref_index >= reference.size()) {
                std::cerr << "Compaction test FAILED: stream has more entries than reference (at least " << (ref_index + 1) << ")" << std::endl;
                reader.Close();
                return 1;
            }
            const KV& ref = reference[ref_index];
            if (key != ref.first || value != ref.second) {
                std::cerr << "Compaction test FAILED: mismatch at index " << ref_index << std::endl;
                reader.Close();
                return 1;
            }
            ref_index++;
        }
        reader.Close();
        if (ref_index != reference.size()) {
            std::cerr << "Compaction test FAILED: reference has " << reference.size()
                      << " entries, stream had " << ref_index << std::endl;
            return 1;
        }
        std::cout << "Compaction test PASSED (" << reference.size() << " entries)." << std::endl;
        return 0;
    }

    // Handle --test-startup
    if (mode == "--test-startup") {
        std::string data_directory = "./test_data";
        if (argc >= 3) {
            data_directory = argv[2];
        }
        
        std::cout << "=== Database Startup Test ===" << std::endl;
        std::cout << "Data directory: " << data_directory << std::endl;
        std::cout << std::endl;
        
        axiom::DatabaseConfig config;
        config.data_directory = data_directory;
        
        // Create database instance (will load bucket metadata and print stats)
        axiom::Database db(config);
        
        // Shutdown database
        db.Shutdown();
        
        std::cout << "Database shutdown complete." << std::endl;
        return 0;
    }
    
    // Handle --dump-keys
    if (mode == "--dump-keys") {
        if (argc < 3) {
            std::cerr << "Error: --dump-keys requires bucket_id and num_to_dump" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        std::string bucket_id = argv[2];
        size_t num_to_dump = 0;
        
        if (argc < 4) {
            std::cerr << "Error: --dump-keys requires num_to_dump" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        num_to_dump = static_cast<size_t>(std::atoi(argv[3]));
        if (num_to_dump < 1) {
            std::cerr << "Error: num_to_dump must be >= 1" << std::endl;
            return 1;
        }
        
        std::string data_directory = "./test_data";
        if (argc > 4) {
            data_directory = argv[4];
        }
        
        DumpKeys(bucket_id, num_to_dump, data_directory);
        return 0;
    }
    
    // Handle --dump-prefix-info
    if (mode == "--dump-prefix-info") {
        if (argc < 3) {
            std::cerr << "Error: --dump-prefix-info requires bucket_id" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        std::string bucket_id = argv[2];
        std::string data_directory = "./test_data";
        if (argc > 3) {
            data_directory = argv[3];
        }
        
        DumpPrefixInfo(bucket_id, data_directory);
        return 0;
    }
    
    // Handle --dump-chunk-separators
    if (mode == "--dump-chunk-separators") {
        if (argc < 4) {
            std::cerr << "Error: --dump-chunk-separators requires bucket_id and chunk_index" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        std::string bucket_id = argv[2];
        size_t chunk_index = static_cast<size_t>(std::atoi(argv[3]));
        
        std::string data_directory = "./test_data";
        if (argc > 4) {
            data_directory = argv[4];
        }
        
        // Load bucket metadata
        axiom::BucketMetadata metadata;
        std::error_code error = metadata.load_from_disk(data_directory, bucket_id);
        if (error) {
            std::cerr << "Error: Failed to load bucket metadata: " << error.message() << std::endl;
            return 1;
        }
        
        // Print chunk separators
        metadata.print_chunk_separators(chunk_index);
        return 0;
    }
    
    // Handle --dump-bmeta
    if (mode == "--dump-bmeta") {
        if (argc < 3) {
            std::cerr << "Error: --dump-bmeta requires a file path" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        axiom::DumpBMeta(argv[2]);
        return 0;
    }
    
    // Handle --dump-vpmeta
    if (mode == "--dump-vpmeta") {
        if (argc < 3) {
            std::cerr << "Error: --dump-vpmeta requires a file path" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        axiom::DumpVPMeta(argv[2]);
        return 0;
    }
    
    // Handle --dump-plmeta
    if (mode == "--dump-plmeta") {
        if (argc < 3) {
            std::cerr << "Error: --dump-plmeta requires a file path" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        axiom::DumpPLMeta(argv[2]);
        return 0;
    }
    
    // Unknown mode
    std::cerr << "Error: Unknown mode '" << mode << "'" << std::endl;
    PrintUsage(argv[0]);
    return 1;
}
