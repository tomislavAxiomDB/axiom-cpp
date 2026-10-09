#pragma once
#include "axiom/slice.h"
#include "axiom/status.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/resource.h>
#include <sys/stat.h>

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Key = std::array<uint8_t, 16>;
std::ostream output(std::cout.rdbuf());
void Emit(Json row) { output << row.dump() << std::endl; }
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Check(axiom::Status status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
Json ProcessIO() {
    std::ifstream stream("/proc/self/io");
    Require(bool(stream), "process I/O counters unavailable");
    Json result; std::string key; uint64_t value;
    while (stream >> key >> value) {
        if (key == "read_bytes:") result["process_read_bytes"] = value;
        if (key == "write_bytes:") result["process_write_bytes"] = value;
        if (key == "cancelled_write_bytes:") result["process_cancelled_write_bytes"] = value;
    }
    Require(result.size() == 3, "incomplete process I/O counters");
    return result;
}
uint64_t Ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
Key Encode(uint64_t group, uint64_t row) {
    Key key{};
    for (unsigned i = 0; i < 8; ++i) {
        key[7 - i] = static_cast<uint8_t>(group >> (8 * i));
        key[15 - i] = static_cast<uint8_t>(row >> (8 * i));
    }
    return key;
}
axiom::Slice Slice(const Key& key) { return {key.data(), key.size()}; }
void Value(const Key& key, std::vector<uint8_t>& value) {
    for (size_t i = 0; i < value.size(); ++i)
        value[i] = static_cast<uint8_t>(key[i % key.size()] ^ (i * 131 + 17));
}
struct Latency {
    std::array<uint64_t, 64 * 32> bins{};
    uint64_t count = 0, maximum = 0;
    long double total = 0;
    void Add(uint64_t ns) {
        ++count; total += ns; maximum = std::max(maximum, ns);
        const uint64_t n = std::max<uint64_t>(ns, 1);
        const unsigned exponent = 63u - __builtin_clzll(n);
        const uint64_t base = uint64_t{1} << exponent;
        ++bins[exponent * 32u + static_cast<size_t>((__uint128_t{n - base} * 32) / base)];
    }
    void Merge(const Latency& other) {
        count += other.count; total += other.total; maximum = std::max(maximum, other.maximum);
        for (size_t i = 0; i < bins.size(); ++i) bins[i] += other.bins[i];
    }
    uint64_t PercentileUpper(uint64_t numerator, uint64_t denominator) const {
        if (!count) return 0;
        const uint64_t rank = static_cast<uint64_t>(
            (__uint128_t{count} * numerator + denominator - 1) / denominator);
        uint64_t seen = 0, upper = 0;
        for (size_t i = 0; i < bins.size(); ++i) {
            seen += bins[i];
            if (seen < rank) continue;
            const __uint128_t base = __uint128_t{1} << (i / 32);
            upper = static_cast<uint64_t>(std::min<__uint128_t>(
                base + ((i % 32 + 1) * base + 31) / 32 - 1, UINT64_MAX));
            break;
        }
        return upper;
    }
    Json Report() const {
        if (!count) return {{"count", 0}};
        return {{"count", count}, {"mean_us", static_cast<double>(total / count / 1000)},
                {"max_us", maximum / 1000.0},
                {"p50_upper_us", PercentileUpper(50, 100) / 1000.0},
                {"p95_upper_us", PercentileUpper(95, 100) / 1000.0},
                {"p99_upper_us", PercentileUpper(99, 100) / 1000.0},
                {"p999_upper_us", PercentileUpper(999, 1000) / 1000.0}};
    }
};
} // namespace
