#include "test_absl_btree_mem.h"

#include <absl/container/btree_map.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <algorithm>
#include <iostream>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if defined(__linux__) && defined(__GLIBC__)
#include <malloc.h>
#endif

namespace {

bool ReadLinuxVmRssKb(long long* out_kb) {
    std::ifstream in("/proc/self/status");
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

#if defined(__linux__) && defined(__GLIBC__) && \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && defined(__GLIBC_MINOR__) && __GLIBC_MINOR__ >= 33))
bool ReadGlibcUordBlksBytes(std::uint64_t* out_bytes) {
    const struct mallinfo2 mi = mallinfo2();
    *out_bytes = static_cast<std::uint64_t>(mi.uordblks);
    return true;
}
#else
bool ReadGlibcUordBlksBytes(std::uint64_t*) {
    return false;
}
#endif

// Separate PRNG stream for delete-order shuffle so `--seed` still drives value RNG identically.
[[nodiscard]] inline std::uint64_t Mix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

void PrintGlibcMallocHeapStats(const char* label) {
#if defined(__linux__) && defined(__GLIBC__) && \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && defined(__GLIBC_MINOR__) && __GLIBC_MINOR__ >= 33))
    const struct mallinfo2 mi = mallinfo2();
    const std::size_t heap_total = mi.arena + mi.hblkhd;
    std::cout << "[glibc malloc] " << label << ": arena+sbrk_heap=" << mi.arena << " B, mmap_heap=" << mi.hblkhd
              << " B (heap_total=" << heap_total
              << " B), in_use(uordblks)=" << mi.uordblks << " B, free_bins(fordblks)=" << mi.fordblks << " B"
              << std::endl;
#elif defined(__linux__) && defined(__GLIBC__)
    std::cout << "[glibc malloc] " << label << ": (use glibc >= 2.33 for mallinfo2 heap stats)" << std::endl;
#else
    (void)label;
#endif
}

}  // namespace

int RunAbseilBtreeMemTest(int argc, char** argv) {
    std::size_t num_insertions = 1'000'000;
    std::size_t num_deletions = 0;
    std::uint64_t seed = 1;

    for (int i = 0; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--num-insertions" || arg == "-n") {
            if (i + 1 >= argc) {
                std::cerr << "Error: " << arg << " requires a value" << std::endl;
                return 1;
            }
            num_insertions = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (arg == "--num-deletions" || arg == "-d") {
            if (i + 1 >= argc) {
                std::cerr << "Error: " << arg << " requires a value" << std::endl;
                return 1;
            }
            num_deletions = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (arg == "--seed") {
            if (i + 1 >= argc) {
                std::cerr << "Error: --seed requires a value" << std::endl;
                return 1;
            }
            seed = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        } else {
            std::cerr << "Unknown argument: " << arg << std::endl;
            return 1;
        }
    }

    if (num_deletions > num_insertions) {
        std::cerr << "Error: --num-deletions (" << num_deletions << ") cannot exceed --num-insertions ("
                  << num_insertions << ")" << std::endl;
        return 1;
    }

    absl::btree_map<std::uint64_t, std::uint64_t> map;

    std::mt19937_64 rng_values(seed);
    std::mt19937_64 rng_shuffle(Mix64(seed));
    std::uniform_int_distribution<std::uint64_t> value_dist;

    std::vector<std::uint32_t> delete_order_u32;
    std::vector<std::uint64_t> delete_order_u64;
    const bool use_u32 = num_insertions <= static_cast<std::size_t>(UINT32_MAX);

    if (num_deletions > 0) {
        // Full id range [0, num_insertions) matches inserted keys; shuffle once, delete first M
        // entries later — no duplicate deletes, all keys in range. Built before any VmRSS/mallinfo
        // baseline so post-insert vs post-delete snapshots both include this auxiliary memory.
        if (use_u32) {
            delete_order_u32.resize(num_insertions);
            std::iota(delete_order_u32.begin(), delete_order_u32.end(), 0u);
            std::shuffle(delete_order_u32.begin(), delete_order_u32.end(), rng_shuffle);
        } else {
            delete_order_u64.resize(num_insertions);
            std::iota(delete_order_u64.begin(), delete_order_u64.end(), 0ull);
            std::shuffle(delete_order_u64.begin(), delete_order_u64.end(), rng_shuffle);
        }
        std::cout << "[setup] shuffled delete key order: " << num_insertions
                  << " distinct ids in [0, " << num_insertions << ") (table resident before baseline)"
                  << std::endl;
    }

    long long kb_before = 0;
    const bool have_rss_before = ReadLinuxVmRssKb(&kb_before);
    std::uint64_t uord_before = 0;
    const bool have_uord_before = ReadGlibcUordBlksBytes(&uord_before);

    if (have_rss_before) {
        std::cout << "[process VmRSS] before btree insertions: " << kb_before << " kB" << std::endl;
    } else {
        std::cout << "[process VmRSS] before btree insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("before btree insertions");

    for (std::size_t i = 0; i < num_insertions; ++i) {
        const std::uint64_t key = static_cast<std::uint64_t>(i);
        map.emplace(key, value_dist(rng_values));
    }

    long long kb_after = 0;
    const bool have_rss_after = ReadLinuxVmRssKb(&kb_after);
    std::uint64_t uord_after = 0;
    const bool have_uord_after = ReadGlibcUordBlksBytes(&uord_after);

    if (have_rss_after) {
        std::cout << "[process VmRSS] after btree insertions: " << kb_after << " kB" << std::endl;
    } else {
        std::cout << "[process VmRSS] after btree insertions: (unavailable)" << std::endl;
    }
    PrintGlibcMallocHeapStats("after btree insertions");

    if (have_rss_before && have_rss_after) {
        const long long d_kb = kb_after - kb_before;
        std::cout << "[process VmRSS] delta (after insertions - before): " << d_kb << " kB" << std::endl;
    }
    if (have_uord_before && have_uord_after) {
        const std::int64_t d = static_cast<std::int64_t>(uord_after - uord_before);
        std::cout << "[glibc malloc] uordblks delta (after insertions - before): " << d << " B" << std::endl;
    } else {
        std::cout << "[glibc malloc] uordblks delta (insertions): (mallinfo2 unavailable on this libc)"
                  << std::endl;
    }

    if (num_deletions > 0) {
        for (std::size_t i = 0; i < num_deletions; ++i) {
            const std::uint64_t key =
                use_u32 ? static_cast<std::uint64_t>(delete_order_u32[i]) : delete_order_u64[i];
            const auto erased = map.erase(key);
            if (erased != 1u) {
                std::cerr << "Internal error: expected erase 1 for key " << key << " got " << erased << std::endl;
                return 1;
            }
        }

#if defined(__linux__) && defined(__GLIBC__)
        const int trim_rc = malloc_trim(0);
        std::cout << "[glibc malloc] malloc_trim(0) after deletions: returned " << trim_rc
                  << " (nonzero if any memory was released to the OS)" << std::endl;
#endif

        long long kb_after_del = 0;
        const bool have_rss_after_del = ReadLinuxVmRssKb(&kb_after_del);
        std::uint64_t uord_after_del = 0;
        const bool have_uord_after_del = ReadGlibcUordBlksBytes(&uord_after_del);

        if (have_rss_after_del) {
            std::cout << "[process VmRSS] after btree deletions: " << kb_after_del << " kB" << std::endl;
        } else {
            std::cout << "[process VmRSS] after btree deletions: (unavailable)" << std::endl;
        }
        PrintGlibcMallocHeapStats("after btree deletions");

        if (have_rss_after && have_rss_after_del) {
            const long long d_kb = kb_after_del - kb_after;
            std::cout << "[process VmRSS] delta (after deletions - after insertions): " << d_kb << " kB"
                      << std::endl;
        }
        if (have_uord_after && have_uord_after_del) {
            const std::int64_t d = static_cast<std::int64_t>(uord_after_del - uord_after);
            std::cout << "[glibc malloc] uordblks delta (after deletions - after insertions): " << d << " B"
                      << std::endl;
        } else {
            std::cout << "[glibc malloc] uordblks delta (deletions): (mallinfo2 unavailable on this libc)"
                      << std::endl;
        }

        if (have_rss_before && have_rss_after_del) {
            const long long d_kb = kb_after_del - kb_before;
            std::cout << "[process VmRSS] delta (after deletions - initial before): " << d_kb << " kB"
                      << std::endl;
        }
        if (have_uord_before && have_uord_after_del) {
            const std::int64_t d = static_cast<std::int64_t>(uord_after_del - uord_before);
            std::cout << "[glibc malloc] uordblks delta (after deletions - initial before): " << d << " B"
                      << std::endl;
        }
    }

    std::cout << "insertions=" << num_insertions << " deletions=" << num_deletions << " btree_size=" << map.size()
              << " seed=" << seed << std::endl;
    return 0;
}
