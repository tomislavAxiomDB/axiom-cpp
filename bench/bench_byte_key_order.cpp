// Standalone candidate screening, not a database throughput claim.
// Build with the same optimization flags for both paths, e.g.:
//   c++ -std=c++17 -O3 -DNDEBUG -Iinclude bench/bench_byte_key_order.cpp -o /tmp/bench_byte_key_order
//   /tmp/bench_byte_key_order [records=262144] [repetitions=7]
// Inputs and pointer resets are outside sort timing. Trials rotate execution
// order, use the same input for all paths, and verify the complete key sequence.
// No item-sized prefix allocation is used by the radix sorter. The separately
// reported cached-comparison kernel models reuse, not the memory layout of a
// memtable snapshot, and reports prefix-construction time explicitly.

#include "byte_key_order.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
struct View { const uint8_t* data; size_t len; };
struct Record { View key; size_t id; };
using PointerRecord = const Record*;
static_assert(sizeof(PointerRecord) == sizeof(void*));
volatile uint64_t observed_checksum = 0;

int OldCompare(View a, View b) {
    const size_t common = std::min(a.len, b.len);
    const int order = common ? std::memcmp(a.data, b.data, common) : 0;
    return order ? order : (a.len > b.len) - (a.len < b.len);
}
int Sign(int value) { return (value > 0) - (value < 0); }
double Milliseconds(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
}
double Median(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    const size_t middle = samples.size() / 2;
    return samples.size() % 2 ? samples[middle]
                             : (samples[middle - 1] + samples[middle]) / 2;
}

void Sort(std::vector<PointerRecord>& records, unsigned method) {
    if (method == 0) {
        std::sort(records.begin(), records.end(), [](PointerRecord a, PointerRecord b) {
            return OldCompare(a->key, b->key) < 0;
        });
    } else if (method == 1) {
        std::sort(records.begin(), records.end(), [](PointerRecord a, PointerRecord b) {
            return axiom::detail::CompareKeyBytes(
                a->key.data, a->key.len, b->key.data, b->key.len) < 0;
        });
    } else {
        axiom::detail::SortByteKeyRecords(records.begin(), records.end(),
            [](PointerRecord record) { return record->key; });
    }
}

void Validate(const std::vector<PointerRecord>& actual,
              const std::vector<PointerRecord>& reference,
              const std::vector<Record>& records) {
    std::vector<uint8_t> seen(actual.size(), 0);
    uint64_t checksum = 0;
    for (size_t i = 0; i < actual.size(); ++i) {
        const Record* record = actual[i];
        if (record->id >= actual.size() || record != &records[record->id] ||
            seen[record->id]++ || OldCompare(record->key, reference[i]->key) != 0) {
            std::fprintf(stderr, "sort sequence/multiset validation failed at %zu\n", i);
            std::abort();
        }
        checksum = checksum * 131 + record->id;
    }
    observed_checksum = checksum;
}

void CachedComparisonScreen(const char* name, const std::vector<Record>& records,
                            size_t repetitions) {
    const size_t count = records.size();
    std::vector<uint64_t> prefixes(count);
    const auto prefix_begin = Clock::now();
    for (size_t i = 0; i < count; ++i)
        prefixes[i] = axiom::detail::KeyPrefix8(records[i].key.data, records[i].key.len);
    const double prefix_ms = Milliseconds(prefix_begin, Clock::now());
    std::array<std::vector<double>, 2> samples;
    uint64_t expected = 0;
    // Each key is compared to the same deterministic partner. Keeping this
    // separate avoids charging either sorter for a prefix-array allocation.
    for (size_t trial = 0; trial < repetitions; ++trial) {
        for (unsigned turn = 0; turn < 2; ++turn) {
            const unsigned method = static_cast<unsigned>((trial + turn) % 2);
            uint64_t checksum = 0;
            const auto begin = Clock::now();
            for (size_t i = 0; i < count; ++i) {
                const size_t partner = (i * 17 + 11) % count;
                const View a = records[i].key, b = records[partner].key;
                const int order = method == 0 ? OldCompare(a, b)
                    : axiom::detail::CompareKeyBytesAfterPrefix(
                        prefixes[i], a.data, a.len, prefixes[partner], b.data, b.len);
                checksum = checksum * 131 + static_cast<unsigned>(Sign(order) + 1);
            }
            const double ms = Milliseconds(begin, Clock::now());
            observed_checksum = checksum;
            if (trial == 0 && turn == 0) expected = checksum;
            if (checksum != expected) {
                std::fprintf(stderr, "cached comparison checksum mismatch\n");
                std::abort();
            }
            samples[method].push_back(ms);
        }
    }
    const double old_ms = Median(samples[0]), cached_ms = Median(samples[1]);
    std::printf("compare dataset=%s pairs=%zu old_ns_per_pair=%.3f "
                "cached_ns_per_pair=%.3f prefix_build_ns_per_key=%.3f "
                "cached_speedup=%.4f (prefix storage/build excluded from reuse timing)\n",
                name, count, old_ms * 1e6 / count, cached_ms * 1e6 / count,
                prefix_ms * 1e6 / count, old_ms / cached_ms);
}

void RunCase(size_t count, size_t repetitions, unsigned pattern) {
    static constexpr const char* names[] = {
        "uniform8", "shared64", "duplicates", "sorted8", "reverse8", "variable0to31"
    };
    const char* name = names[pattern];
    std::mt19937_64 random(0x943cf682db1705ULL + pattern);
    const size_t width = pattern == 1 ? 80 : (pattern == 5 ? 32 : 8);
    std::vector<uint8_t> arena(count * width);
    std::vector<Record> records(count);
    std::vector<PointerRecord> input(count), reference(count), work(count);
    for (size_t i = 0; i < count; ++i) {
        uint8_t* key = arena.data() + i * width;
        for (size_t byte = 0; byte < width; ++byte) key[byte] = static_cast<uint8_t>(random());
        const size_t length = pattern == 5 ? random() % 32 : width;
        if (pattern == 1) std::fill_n(key, 64, 0xfa);
        if (pattern == 2) {
            std::fill_n(key, width, 0);
            key[width - 1] = static_cast<uint8_t>(i % 31);
        }
        records[i] = {{key, length}, i};
        input[i] = &records[i];
    }
    reference = input;
    Sort(reference, 0);
    if (pattern == 3 || pattern == 4) {
        input = reference;
        if (pattern == 4) std::reverse(input.begin(), input.end());
    }
    // One untimed warm-up for every implementation, not just the candidate.
    for (unsigned method = 0; method < 3; ++method) {
        work = input;
        Sort(work, method);
        Validate(work, reference, records);
    }
    std::array<std::vector<double>, 3> samples;
    for (size_t trial = 0; trial < repetitions; ++trial) {
        std::array<double, 3> elapsed{};
        for (unsigned turn = 0; turn < 3; ++turn) {
            const unsigned method = static_cast<unsigned>((trial + turn) % 3);
            work = input;
            const auto begin = Clock::now();
            Sort(work, method);
            elapsed[method] = Milliseconds(begin, Clock::now());
            Validate(work, reference, records);
            samples[method].push_back(elapsed[method]);
        }
        std::printf("trial dataset=%s n=%zu trial=%zu old_ms=%.6f prefix_ms=%.6f radix_ms=%.6f\n",
                    name, count, trial, elapsed[0], elapsed[1], elapsed[2]);
    }
    const double old_ms = Median(samples[0]);
    const double prefix_ms = Median(samples[1]);
    const double radix_ms = Median(samples[2]);
    std::printf("sort dataset=%s n=%zu repetitions=%zu old_median_ms=%.6f "
                "prefix_median_ms=%.6f radix_median_ms=%.6f "
                "prefix_speedup=%.4f radix_speedup=%.4f pointer_bytes=%zu\n",
                name, count, repetitions, old_ms, prefix_ms, radix_ms,
                old_ms / prefix_ms, old_ms / radix_ms, count * sizeof(PointerRecord));
    CachedComparisonScreen(name, records, repetitions);
}

bool ParseSize(const char* text, size_t* value) {
    if (!text || !*text || *text == '-') return false;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 10);
    if (*end || parsed == 0 || parsed > std::numeric_limits<size_t>::max()) return false;
    *value = static_cast<size_t>(parsed);
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    size_t count = 262144, repetitions = 7;
    if (argc > 3 || (argc > 1 && !ParseSize(argv[1], &count)) ||
        (argc > 2 && !ParseSize(argv[2], &repetitions)) ||
        count > std::numeric_limits<size_t>::max() / 80 || repetitions > 1000) {
        std::fprintf(stderr, "usage: %s [positive record count] [repetitions 1..1000]\n", argv[0]);
        return 2;
    }
    std::printf("byte-key microbenchmark: fixed seeds, rotated A/B/C order; "
                "median sort-only timing; screening, not DB performance\n");
    for (unsigned pattern = 0; pattern < 6; ++pattern) RunCase(count, repetitions, pattern);
    std::printf("validation_checksum=%llu\n", static_cast<unsigned long long>(observed_checksum));
}
