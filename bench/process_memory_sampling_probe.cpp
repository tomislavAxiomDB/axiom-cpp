// Standalone, no database/device access:
// c++ -O2 -std=c++17 -pthread bench/process_memory_sampling_probe.cpp -o PROBE
// PROBE --run [--resident-mib 1024] [--sparse-gib 64] [--samples 8]
// Default workload touches about 1 GiB and reserves another 64 GiB of VA.
// Run only after explicit approval; compiling does not execute the workload.
// Percentiles are fixed-histogram upper bounds, not unbounded sample vectors.
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>

#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;
constexpr uint64_t kPage = 4096;
constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kGiB = 1ull << 30;
constexpr uint64_t kQuantum = 256 * kMiB;
constexpr size_t kRegions = 5;
constexpr size_t kWorkers = 4;
constexpr size_t kScratchRegions = 128;

void Check(bool good, const char* message) {
    if (!good) throw std::runtime_error(message);
}
uint64_t Nanos(Clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}
struct Fd {
    int fd = -1;
    ~Fd() { if (fd >= 0) ::close(fd); }
};

struct Histogram {
    // Four sub-buckets per power of two: <=25% rounding, fixed 2 KiB.
    std::array<uint64_t, 257> bins{};
    uint64_t count = 0, sum = 0, maximum = 0, over_1ms = 0;
    void Add(uint64_t ns) {
        size_t bin = 0;
        if (ns != 0) {
            const unsigned exponent = 63u - __builtin_clzll(ns);
            const uint64_t base = uint64_t{1} << exponent;
            const unsigned sub = static_cast<unsigned>(
                static_cast<__uint128_t>(ns - base) * 4 / base);
            bin = 1 + exponent * 4 + sub;
        }
        ++bins[bin];
        ++count;
        sum += ns;
        maximum = std::max(maximum, ns);
        over_1ms += ns > 1000000;
    }
    void Merge(const Histogram& other) {
        for (size_t i = 0; i < bins.size(); ++i) bins[i] += other.bins[i];
        count += other.count;
        sum += other.sum;
        maximum = std::max(maximum, other.maximum);
        over_1ms += other.over_1ms;
    }
    uint64_t QuantileUpper(unsigned percentile) const {
        if (!count) return 0;
        const uint64_t rank = (count * percentile + 99) / 100;
        uint64_t seen = 0;
        for (size_t i = 0; i < bins.size(); ++i) {
            seen += bins[i];
            if (seen < rank) continue;
            if (i == 0) return 0;
            const unsigned exponent = static_cast<unsigned>((i - 1) / 4);
            const unsigned sub = static_cast<unsigned>((i - 1) % 4);
            const __uint128_t limit = (static_cast<__uint128_t>(1) << exponent) *
                                      (5 + sub) / 4;
            return static_cast<uint64_t>(std::min<__uint128_t>(
                limit, std::numeric_limits<uint64_t>::max()));
        }
        return maximum;
    }
};
void PrintHistogram(const char* label, const Histogram& h) {
    std::cout << ' ' << label << "_count=" << h.count
              << ' ' << label << "_mean_us=" << (h.count ? h.sum / 1000.0 / h.count : 0)
              << ' ' << label << "_p50_upper_us=" << h.QuantileUpper(50) / 1000.0
              << ' ' << label << "_p99_upper_us=" << h.QuantileUpper(99) / 1000.0
              << ' ' << label << "_max_us=" << h.maximum / 1000.0
              << ' ' << label << "_over_1ms=" << h.over_1ms;
}

struct Region {
    const char* name = nullptr;
    uint8_t* address = nullptr;
    uint64_t bytes = 0, expected_rss = 0;
    ~Region() { if (address) ::munmap(address, bytes); }
    void Open(const char* label, uint64_t size) {
        name = label;
        bytes = size;
        void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        Check(p != MAP_FAILED, "fixture mmap failed");
        address = static_cast<uint8_t*>(p);
        Check(::prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME,
                      reinterpret_cast<unsigned long>(address),
                      static_cast<unsigned long>(bytes), name) == 0,
              "naming fixture VMA failed");
        Check(::madvise(address, bytes, MADV_NOHUGEPAGE) == 0,
              "MADV_NOHUGEPAGE failed");
    }
    void Touch(size_t stride_pages = 1) {
        volatile uint8_t* const target = address;
        for (uint64_t offset = 0; offset < bytes; offset += stride_pages * kPage)
            target[offset] = 0x5a;
        expected_rss = ((bytes / kPage + stride_pages - 1) / stride_pages) * kPage;
    }
};
using Regions = std::array<Region, kRegions>;
using Rss = std::array<uint64_t, kRegions>;

Rss Smaps(const Regions& regions) {
    // Read the COMPLETE smaps stream, matching the old observer's kernel walk.
    // Only the stable, named fixture VMAs are included in the RSS oracle.
    std::ifstream input("/proc/self/smaps");
    Check(input.good(), "open smaps failed");
    std::string line;
    int selected = -1;
    Rss out{};
    while (std::getline(input, line)) {
        unsigned long long begin = 0, end = 0;
        char permissions[5]{};
        if (std::sscanf(line.c_str(), "%llx-%llx %4s", &begin, &end, permissions) == 3) {
            selected = -1;
            for (size_t i = 0; i < regions.size(); ++i) {
                const auto& r = regions[i];
                const uint64_t start = reinterpret_cast<uintptr_t>(r.address);
                if (begin >= start && end <= start + r.bytes &&
                    line.find(r.name) != std::string::npos) selected = static_cast<int>(i);
            }
        } else if (selected >= 0 && line.rfind("Rss:", 0) == 0) {
            unsigned long long kib = 0;
            Check(std::sscanf(line.c_str(), "Rss: %llu kB", &kib) == 1,
                  "invalid smaps RSS field");
            out[static_cast<size_t>(selected)] += kib * 1024;
        }
    }
    Check(input.eof(), "smaps read failed");
    return out;
}

struct ScanStats {
    uint64_t ioctls = 0, returned_regions = 0, full_vectors = 0;
    Histogram ioctl_wall;
};
Rss BoundedScan(int pagemap_fd, const Regions& regions, ScanStats& stats) {
    std::array<page_region, kScratchRegions> scratch{};
    Rss out{};
    for (size_t i = 0; i < regions.size(); ++i) {
        const uint64_t begin = reinterpret_cast<uintptr_t>(regions[i].address);
        const uint64_t end = begin + regions[i].bytes;
        for (uint64_t quantum = begin; quantum < end;) {
            const uint64_t limit = quantum + std::min(kQuantum, end - quantum);
            uint64_t cursor = quantum;
            while (cursor < limit) {
                pm_scan_arg arg{};
                arg.size = sizeof(arg);
                arg.flags = 0;  // Observational only: never write-protect pages.
                arg.start = cursor;
                arg.end = limit;
                arg.vec = reinterpret_cast<uintptr_t>(scratch.data());
                arg.vec_len = scratch.size();
                arg.category_mask = PAGE_IS_PRESENT | PAGE_IS_PFNZERO;
                arg.category_inverted = PAGE_IS_PFNZERO;
                arg.return_mask = PAGE_IS_PRESENT;
                const auto started = Clock::now();
                int count;
                do { count = ::ioctl(pagemap_fd, PAGEMAP_SCAN, &arg); }
                while (count < 0 && errno == EINTR);
                stats.ioctl_wall.Add(Nanos(Clock::now() - started));
                if (count < 0) {
                    throw std::runtime_error(std::string("PAGEMAP_SCAN failed: ") +
                                             std::strerror(errno));
                }
                Check(static_cast<size_t>(count) <= scratch.size() &&
                      arg.walk_end > cursor && arg.walk_end <= limit,
                      "invalid/no-progress PAGEMAP_SCAN result");
                ++stats.ioctls;
                stats.returned_regions += count;
                stats.full_vectors += static_cast<size_t>(count) == scratch.size();
                uint64_t prior_end = cursor;
                for (int n = 0; n < count; ++n) {
                    const auto& r = scratch[static_cast<size_t>(n)];
                    Check(r.start >= prior_end && r.start < r.end &&
                          r.end <= arg.walk_end && !(r.start % kPage) &&
                          !(r.end % kPage) && r.categories == PAGE_IS_PRESENT,
                          "invalid PAGEMAP_SCAN page region");
                    out[i] += r.end - r.start;
                    prior_end = r.end;
                }
                cursor = arg.walk_end;
            }
            quantum = limit;
        }
    }
    return out;
}

void Validate(const Regions& regions, const Rss& smaps, const Rss& scan) {
    for (size_t i = 0; i < regions.size(); ++i) {
        std::cout << "CHECK name=" << regions[i].name << " virtual_bytes=" << regions[i].bytes
                  << " expected_rss_bytes=" << regions[i].expected_rss
                  << " smaps_rss_bytes=" << smaps[i] << " scan_rss_bytes=" << scan[i] << '\n';
        Check(smaps[i] == regions[i].expected_rss && scan[i] == smaps[i],
              "quiescent resident/zero/discard/fragment oracle mismatch");
    }
}

struct ChurnStats {
    Histogram maps, unmaps;
    uint64_t errors = 0;
};
void Churn(std::atomic<bool>& stop, std::atomic<unsigned>& ready,
           std::atomic<bool>& start, ChurnStats& stats) {
    ready.fetch_add(1, std::memory_order_release);
    while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
    while (!stop.load(std::memory_order_relaxed)) {
        const auto before_map = Clock::now();
        void* p = ::mmap(nullptr, 64 * 1024, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        stats.maps.Add(Nanos(Clock::now() - before_map));
        if (p == MAP_FAILED) { ++stats.errors; break; }
        *static_cast<volatile uint8_t*>(p) = 1;
        const auto before_unmap = Clock::now();
        const int result = ::munmap(p, 64 * 1024);
        stats.unmaps.Add(Nanos(Clock::now() - before_unmap));
        if (result != 0) { ++stats.errors; break; }
    }
}

void Phase(bool scan_mode, unsigned samples, int pagemap_fd,
           const Regions& regions) {
    std::atomic<bool> stop{false}, start{false};
    std::atomic<unsigned> ready{0};
    std::array<ChurnStats, kWorkers> stats{};
    std::array<std::thread, kWorkers> workers;
    struct Join {
        std::atomic<bool>& stop;
        std::atomic<bool>& start;
        std::array<std::thread, kWorkers>& workers;
        ~Join() {
            stop.store(true, std::memory_order_relaxed);
            start.store(true, std::memory_order_release);
            for (auto& worker : workers) if (worker.joinable()) worker.join();
        }
    } join{stop, start, workers};
    for (size_t i = 0; i < workers.size(); ++i)
        workers[i] = std::thread(Churn, std::ref(stop), std::ref(ready),
                                 std::ref(start), std::ref(stats[i]));
    while (ready.load(std::memory_order_acquire) != kWorkers) std::this_thread::yield();
    Histogram sample_wall;
    ScanStats scan_stats;
    const auto begun = Clock::now();
    start.store(true, std::memory_order_release);
    for (unsigned i = 0; i < samples; ++i) {
        std::this_thread::sleep_until(begun + std::chrono::milliseconds(250) * i);
        const auto sample_begin = Clock::now();
        const Rss rss = scan_mode ? BoundedScan(pagemap_fd, regions, scan_stats)
                                  : Smaps(regions);
        sample_wall.Add(Nanos(Clock::now() - sample_begin));
        for (size_t r = 0; r < regions.size(); ++r)
            Check(rss[r] == regions[r].expected_rss,
                  "stable named-region RSS changed during independent churn");
    }
    std::this_thread::sleep_until(begun + std::chrono::milliseconds(250) * samples);
    stop.store(true, std::memory_order_relaxed);
    for (auto& worker : workers) worker.join();
    const uint64_t elapsed = Nanos(Clock::now() - begun);
    ChurnStats total;
    for (const auto& s : stats) {
        total.maps.Merge(s.maps);
        total.unmaps.Merge(s.unmaps);
        total.errors += s.errors;
    }
    Check(total.errors == 0, "mapping churn syscall failed");
    std::cout << "PHASE mode=" << (scan_mode ? "bounded_scan" : "smaps")
              << " seconds=" << elapsed / 1e9 << " samples=" << samples
              << " cadence_ms=250 workers=" << kWorkers
              << " churn_ops_per_second=" << total.maps.count * 1e9 / elapsed
              << " scan_ioctls=" << scan_stats.ioctls
              << " returned_regions=" << scan_stats.returned_regions
              << " full_vectors=" << scan_stats.full_vectors;
    PrintHistogram("sample_wall", sample_wall);
    PrintHistogram("scan_ioctl_wall", scan_stats.ioctl_wall);
    PrintHistogram("mmap_wall", total.maps);
    PrintHistogram("munmap_wall", total.unmaps);
    std::cout << '\n';
}

uint64_t Number(const char* text) {
    const std::string s(text);
    Check(!s.empty() && s.find_first_not_of("0123456789") == std::string::npos,
          "invalid unsigned argument");
    return std::stoull(s);
}
}  // namespace

int main(int argc, char** argv) {
    try {
        uint64_t resident_mib = 1024, sparse_gib = 64, samples = 8;
        bool run = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg(argv[i]);
            if (arg == "--run") { run = true; continue; }
            Check(i + 1 < argc, "option requires a value");
            const uint64_t value = Number(argv[++i]);
            if (arg == "--resident-mib") resident_mib = value;
            else if (arg == "--sparse-gib") sparse_gib = value;
            else if (arg == "--samples") samples = value;
            else throw std::runtime_error("unknown option");
        }
        Check(run, "explicit --run required (default touches 1 GiB)");
        Check(resident_mib >= 1 && resident_mib <= 4096 &&
              sparse_gib >= 1 && sparse_gib <= 256 && samples >= 1 && samples <= 80,
              "bounds: resident 1..4096 MiB, sparse 1..256 GiB, samples 1..80");
        Check(::sysconf(_SC_PAGESIZE) == static_cast<long>(kPage), "4 KiB pages required");
        std::cout << std::fixed << std::setprecision(3)
                  << "CONFIG resident_mib=" << resident_mib << " sparse_gib=" << sparse_gib
                  << " scan_quantum_bytes=" << kQuantum << " scan_scratch_regions="
                  << kScratchRegions << " scan_scratch_bytes=" << sizeof(page_region) * kScratchRegions
                  << " scan_flags=0 exclude_pfnzero=1 thp=disabled\n";
        Fd pagemap{::open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC)};
        Check(pagemap.fd >= 0, "open pagemap failed");
        Regions regions;
        regions[0].Open("pm-probe-resident", resident_mib * kMiB);
        regions[0].Touch();
        regions[1].Open("pm-probe-sparse", sparse_gib * kGiB);
        regions[2].Open("pm-probe-readzero", 16 * kMiB);
        volatile uint8_t zero_sum = 0;
        for (uint64_t offset = 0; offset < regions[2].bytes; offset += kPage)
            zero_sum |= static_cast<volatile uint8_t*>(regions[2].address)[offset];
        Check(zero_sum == 0, "anonymous read-zero content mismatch");
        regions[3].Open("pm-probe-discard", 16 * kMiB);
        regions[3].Touch();
        Check(::madvise(regions[3].address, 8 * kMiB, MADV_DONTNEED) == 0,
              "fixture DONTNEED failed");
        regions[3].expected_rss -= 8 * kMiB;
        regions[4].Open("pm-probe-fragmented", 4 * kMiB);
        regions[4].Touch(2);  // 512 regions force bounded-vector continuation.
        ScanStats check_stats;
        const auto oracle = Smaps(regions);
        Validate(regions, oracle, BoundedScan(pagemap.fd, regions, check_stats));
        Check(check_stats.full_vectors >= 3, "fragmented scan did not exercise continuation");
        std::cout << "NOTE mmap_wall includes syscall/scheduling time, not isolated lock wait; "
                     "smaps walks all VMAs, scan walks only the five stable fixture VMAs.\n";
        Phase(false, static_cast<unsigned>(samples), pagemap.fd, regions);
        Phase(true, static_cast<unsigned>(samples), pagemap.fd, regions);
        ScanStats final_stats;
        Validate(regions, Smaps(regions), BoundedScan(pagemap.fd, regions, final_stats));
        std::cout << "PASS bounded observational scan, resident oracle, and mapping churn completed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
