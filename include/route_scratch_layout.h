#pragma once

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace axiom {

// An ephemeral route extent still occupies 16 bytes. Its existing 64-bit
// location stores the file number in three otherwise-zero alignment bits;
// decode it before issuing I/O. No per-record or per-extent storage is added.
// Full blocks and short aligned tails each stay within ONE physical file.
class RouteScratchLayout {
public:
    static constexpr size_t kMaxFiles = 8;
    static constexpr uint64_t kAlignment = 4096;

    RouteScratchLayout(size_t files, uint64_t block_bytes, uint64_t max_blocks)
        : files_(files), block_bytes_(block_bytes), max_blocks_(max_blocks) {
        if (!files || files > kMaxFiles || !block_bytes ||
            block_bytes % kAlignment || !max_blocks ||
            block_bytes > static_cast<uint64_t>(INT64_MAX) ||
            max_blocks > static_cast<uint64_t>(INT64_MAX) / block_bytes) {
            throw std::invalid_argument("invalid route scratch geometry");
        }
        for (auto& offset : next_offset_) offset.store(0, std::memory_order_relaxed);
    }

    size_t files() const { return files_; }

    // Round-robin block assignment bounds each file by its maximum number of
    // full blocks. Across files the reservation is EXACTLY the old capacity,
    // even when max_blocks is not divisible by files. Short tails use less.
    uint64_t Capacity(size_t file) const {
        if (file >= files_) throw std::out_of_range("route scratch file");
        return (max_blocks_ / files_ + (file < max_blocks_ % files_)) *
               block_bytes_;
    }

    uint64_t Allocate(size_t bytes) {
        if (!bytes || bytes > block_bytes_ || bytes % kAlignment)
            throw std::invalid_argument("invalid route scratch block length");
        const uint64_t block = next_block_.fetch_add(1, std::memory_order_relaxed);
        if (block >= max_blocks_)
            throw std::length_error("route scratch extent capacity exceeded");
        const size_t file = block % files_;
        const uint64_t offset = next_offset_[file].fetch_add(
            bytes, std::memory_order_relaxed);
        // The block-ticket bound proves this; retain a checked boundary at the
        // I/O address construction site. A failed allocation is terminal.
        if (offset > Capacity(file) || bytes > Capacity(file) - offset)
            throw std::length_error("route scratch file capacity exceeded");
        return offset | file;
    }

    size_t File(uint64_t location) const {
        const size_t file = location & (kMaxFiles - 1);
        if (file >= files_ || Offset(location) % kAlignment)
            throw std::invalid_argument("invalid route scratch location");
        return file;
    }

    static uint64_t Offset(uint64_t location) {
        return location & ~uint64_t{kMaxFiles - 1};
    }

    // Exact physical payload accounting after all producers have joined.
    uint64_t WrittenBytes() const {
        uint64_t total = 0;
        for (size_t file = 0; file < files_; ++file)
            total += next_offset_[file].load(std::memory_order_relaxed);
        return total;
    }

private:
    const size_t files_;
    const uint64_t block_bytes_;
    const uint64_t max_blocks_;
    std::atomic<uint64_t> next_block_{0};
    std::array<std::atomic<uint64_t>, kMaxFiles> next_offset_{};
};

// Experimental, process-constant A/B switch. Keep one file as the default
// until representative uninstrumented engine measurements justify a change.
inline size_t RouteScratchFileCount() {
    static const size_t count = [] {
        const char* value = std::getenv("AXIOM_ROUTE_SCRATCH_FILES");
        if (!value || !*value) return size_t{1};
        char* end = nullptr;
        errno = 0;
        const unsigned long parsed = std::strtoul(value, &end, 10);
        if (errno || *value == '-' || *end || !parsed ||
            parsed > RouteScratchLayout::kMaxFiles) {
            throw std::invalid_argument("AXIOM_ROUTE_SCRATCH_FILES must be 1..8");
        }
        return static_cast<size_t>(parsed);
    }();
    return count;
}

}  // namespace axiom
