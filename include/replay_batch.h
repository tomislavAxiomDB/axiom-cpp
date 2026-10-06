#pragma once

#include "storage_io.h"
#ifndef ZSTD_STATIC_LINKING_ONLY
#define ZSTD_STATIC_LINKING_ONLY
#endif
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>

namespace axiom::detail {

struct ReplayBatchRecord {
    uint64_t hash;
    uint32_t file;
};
static_assert(sizeof(ReplayBatchRecord) == 16);

// Same maximum parallelism as PutHashBatchDirect: caller plus three helpers.
// A failed lane never skips the completion barrier or outlives its captures.
class ReplayWorkers {
public:
    static constexpr size_t kLanes = 4;
    ReplayWorkers() {
        try {
            for (size_t lane = 1; lane < kLanes; ++lane)
                threads_[lane - 1] = std::thread([this, lane] { Worker(lane); });
        } catch (...) { Stop(); throw; }
    }
    ~ReplayWorkers() { Stop(); }
    ReplayWorkers(const ReplayWorkers&) = delete;

    template<class Work> void Run(Work&& work) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            work_ = std::forward<Work>(work);
            error_ = nullptr;
            pending_ = kLanes - 1;
            ++generation_;
        }
        ready_.notify_all();
        Invoke(0);
        std::unique_lock<std::mutex> lock(mutex_);
        finished_.wait(lock, [&] { return pending_ == 0; });
        work_ = {};
        if (error_) std::rethrow_exception(error_);
    }

private:
    void Invoke(size_t lane) noexcept {
        try { work_(lane); }
        catch (...) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!error_) error_ = std::current_exception();
        }
    }
    void Worker(size_t lane) {
        uint64_t seen = 0;
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            ready_.wait(lock, [&] { return stop_ || generation_ != seen; });
            if (stop_) return;
            seen = generation_;
            lock.unlock();
            Invoke(lane);
            lock.lock();
            if (--pending_ == 0) finished_.notify_one();
        }
    }
    void Stop() noexcept {
        { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; }
        ready_.notify_all();
        for (auto& thread : threads_) if (thread.joinable()) thread.join();
    }
    std::array<std::thread, kLanes - 1> threads_;
    std::mutex mutex_;
    std::condition_variable ready_, finished_;
    std::function<void(size_t)> work_;
    std::exception_ptr error_;
    uint64_t generation_ = 0;
    size_t pending_ = 0;
    bool stop_ = false;
};

// Validation uses the legacy two-file-buffer ceiling. Once the physical
// population is known, startup borrows the configured memtable pipeline plus
// one bit per recovered physical route. All staging, radix and decoder storage
// shares this one ceiling and is released before normal memtable operation.
class ReplayBatchWorkspace {
public:
    static constexpr size_t kMaxFileBytes = 64u << 20;
    static constexpr size_t kMemoryCeiling = 2 * kMaxFileBytes + (4u << 20);
    static constexpr size_t kFixedAllowance = 1u << 20;
    static constexpr size_t kInputBytes = 4u << 20;
    static constexpr size_t kOutputBytes = 128u << 10;
    static constexpr size_t kAlignment = 4096;

    explicit ReplayBatchWorkspace(ReplayWorkers& workers) : workers_(workers) {
        Configure(kMemoryCeiling, sizeof(ReplayBatchRecord));
    }
    static size_t Budget(size_t pipeline_bytes, uint64_t physical_entries) {
        const uint64_t route_allowance = physical_entries / 8 + (physical_entries % 8 != 0);
        if (route_allowance > SIZE_MAX - pipeline_bytes)
            throw std::overflow_error("replay workspace budget overflow");
        return std::max(kMemoryCeiling, pipeline_bytes + static_cast<size_t>(route_allowance));
    }
    void Prepare(size_t pipeline_bytes, uint64_t physical_entries, bool compact) {
        Configure(Budget(pipeline_bytes, physical_entries),
                  compact ? sizeof(uint64_t) : sizeof(ReplayBatchRecord));
    }
    template<class Record> Record* Records() {
        if (sizeof(Record) != record_bytes_) throw std::logic_error("replay record width mismatch");
        return reinterpret_cast<Record*>(records_);
    }
    ReplayBatchRecord* records() { return Records<ReplayBatchRecord>(); }
    size_t capacity() const { return capacity_; }
    size_t memory_ceiling() const { return memory_ceiling_; }
    size_t record_bytes() const { return record_bytes_; }
    // Sort is complete before chunk apply starts. Its unused half can fund
    // per-lane packed merges without another allocation or retained capacity.
    size_t merge_bytes() const {
        return (capacity_ * record_bytes_ / ReplayWorkers::kLanes) & ~size_t{63};
    }
    uint8_t* merge_buffer(size_t lane) { return scratch_ + lane * merge_bytes(); }

    // Parallel positional reads issue up to four independent aligned requests.
    // The decoder consumes only after their barrier. Sort/apply can reuse those
    // same workers from a record callback; no I/O worker remains outstanding.
    template<class Visit>
    void ReadFile(const std::string& path, size_t compressed_bytes,
                  uint32_t minimum_bits, Visit&& visit) {
        if (compressed_bytes == 0 || compressed_bytes > kMaxFileBytes)
            throw std::runtime_error("invalid replay witness size");
        struct Descriptor {
            int value;
            ~Descriptor() { if (value >= 0) storage::close(value); }
        } fd{storage::open(path.c_str(), O_RDONLY)};
        if (fd.value < 0) throw std::runtime_error("cannot open replay witness: " + path);
        Check(ZSTD_DCtx_reset(decoder_, ZSTD_reset_session_only));
        Check(ZSTD_DCtx_setParameter(decoder_, ZSTD_d_windowLogMax, 26));
        uint64_t expected = 0, decoded = 0;
        size_t carry = 0;
        std::array<uint8_t, 9> pending{};
        size_t remaining = 1;
        auto parse = [&](const uint8_t* bytes, size_t count) {
            size_t offset = 0;
            while (offset < count || carry != 0) {
                const uint32_t bits = carry ? pending[0] : bytes[offset];
                if (bits == 0 || bits > 64 || bits < minimum_bits)
                    throw std::runtime_error("malformed or too-narrow replay witness");
                const size_t size = 1 + (bits + 7) / 8;
                const uint8_t* record = bytes + offset;
                if (carry) {
                    const size_t take = std::min(size - carry, count - offset);
                    std::memcpy(pending.data() + carry, record, take);
                    carry += take; offset += take;
                    if (carry != size) break;
                    record = pending.data();
                    carry = 0;
                } else if (size > count - offset) {
                    carry = count - offset;
                    std::memcpy(pending.data(), record, carry);
                    break;
                } else { offset += size; }
                uint64_t prefix = 0;
                for (size_t i = 1; i < size; ++i)
                    prefix |= uint64_t{record[i]} << (8 * (i - 1));
                visit(bits == 64 ? prefix : prefix << (64 - bits), bits);
            }
        };
        for (size_t offset = 0; offset < compressed_bytes; offset += kInputBytes) {
            const size_t size = std::min(kInputBytes, compressed_bytes - offset);
            workers_.Run([&](size_t lane) {
                const size_t begin = lane * (kInputBytes / ReplayWorkers::kLanes);
                if (begin >= size) return;
                const size_t bytes = std::min(kInputBytes / ReplayWorkers::kLanes, size - begin);
                const size_t aligned = bytes & ~(kAlignment - 1);
                ReadExact(fd.value, input_ + begin, aligned, offset + begin);
                ReadExact(fd.value, input_ + begin + aligned, bytes - aligned,
                          offset + begin + aligned);
            });
            if (offset == 0) {
                expected = ZSTD_getFrameContentSize(input_, size);
                if (expected == ZSTD_CONTENTSIZE_ERROR || expected == ZSTD_CONTENTSIZE_UNKNOWN ||
                    expected > kMaxFileBytes)
                    throw std::runtime_error("invalid replay compressed frame");
            }
            ZSTD_inBuffer input{input_, size, 0};
            do {
                ZSTD_outBuffer output{output_, kOutputBytes, 0};
                remaining = ZSTD_decompressStream(decoder_, &output, &input);
                Check(remaining);
                decoded += output.pos;
                if (decoded > expected) throw std::runtime_error("replay witness expanded past its bound");
                parse(output_, output.pos);
                if (remaining == 0) {
                    if (input.pos != input.size || offset + size != compressed_bytes)
                        throw std::runtime_error("trailing replay witness data");
                    break;
                }
                if (input.pos == input.size && output.pos < output.size) break;
            } while (true);
        }
        if (remaining != 0 || decoded != expected || carry != 0)
            throw std::runtime_error("truncated replay witness");
    }

    // Stable LSD radix: slot ascending, durable file ordinal descending.
    // Per-lane prefix sums preserve input order without atomics in the scatter.
    template<class SlotKey> void Sort(size_t count, const SlotKey& slot_key) {
        Sort<ReplayBatchRecord>(count, slot_key, [](const auto& record) { return record.file; });
    }
    template<class Record, class SlotKey, class FileKey>
    void Sort(size_t count, const SlotKey& slot_key, const FileKey& file_key) {
        if (count > capacity_) throw std::runtime_error("replay batch overflow");
        if (count < 2) return;
        Record* source = Records<Record>();
        Record* destination = reinterpret_cast<Record*>(scratch_);
        std::array<uint64_t, ReplayWorkers::kLanes> slot_difference{};
        std::array<uint32_t, ReplayWorkers::kLanes> file_difference{};
        const uint64_t first_slot = slot_key(source[0]);
        workers_.Run([&](size_t lane) {
            for (size_t i = count * lane / ReplayWorkers::kLanes;
                 i < count * (lane + 1) / ReplayWorkers::kLanes; ++i) {
                slot_difference[lane] |= first_slot ^ slot_key(source[i]);
                file_difference[lane] |= file_key(source[0]) ^ file_key(source[i]);
            }
        });
        for (size_t lane = 1; lane < ReplayWorkers::kLanes; ++lane) {
            slot_difference[0] |= slot_difference[lane];
            file_difference[0] |= file_difference[lane];
        }
        std::array<std::array<size_t, 256>, ReplayWorkers::kLanes> counts;
        auto pass = [&](auto&& key) {
            workers_.Run([&](size_t lane) {
                counts[lane].fill(0);
                for (size_t i = count * lane / ReplayWorkers::kLanes;
                     i < count * (lane + 1) / ReplayWorkers::kLanes; ++i)
                    ++counts[lane][key(source[i])];
            });
            size_t offset = 0;
            for (size_t key = 0; key < 256; ++key)
                for (size_t lane = 0; lane < ReplayWorkers::kLanes; ++lane) {
                    const size_t size = counts[lane][key];
                    counts[lane][key] = offset;
                    offset += size;
                }
            workers_.Run([&](size_t lane) {
                for (size_t i = count * lane / ReplayWorkers::kLanes;
                     i < count * (lane + 1) / ReplayWorkers::kLanes; ++i)
                    destination[counts[lane][key(source[i])]++] = source[i];
            });
            std::swap(source, destination);
        };
        for (unsigned shift = 0; shift < 32; shift += 8)
            if ((file_difference[0] >> shift) & 255u)
                pass([&](const auto& record) { return uint8_t((~file_key(record)) >> shift); });
        for (unsigned shift = 0; shift < 64; shift += 8)
            if ((slot_difference[0] >> shift) & 255u)
                pass([&](const auto& record) { return uint8_t(slot_key(record) >> shift); });
        if (reinterpret_cast<uint8_t*>(source) != records_) std::swap(records_, scratch_);
    }

private:
    void Configure(size_t ceiling, size_t record_bytes) {
        if (ceiling < kMemoryCeiling) throw std::invalid_argument("replay workspace below decoder bound");
        // Validation has drained its decoder before reconfiguration. Release
        // its allocation BEFORE acquiring the larger startup loan.
        memory_.reset();
        decoder_ = nullptr;
        void* memory = nullptr;
        if (posix_memalign(&memory, kAlignment, ceiling - kFixedAllowance) != 0)
            throw std::bad_alloc();
        memory_.reset(static_cast<uint8_t*>(memory));
        memory_ceiling_ = ceiling;
        record_bytes_ = record_bytes;
        input_ = memory_.get();
        output_ = input_ + kInputBytes;
        const size_t decoder_offset = kInputBytes + kOutputBytes;
        const size_t decoder_bytes = ZSTD_estimateDStreamSize(kMaxFileBytes);
        if (ZSTD_isError(decoder_bytes) || decoder_bytes > kMaxFileBytes + (2u << 20))
            throw std::runtime_error("unbounded replay decoder workspace");
        decoder_ = ZSTD_initStaticDStream(memory_.get() + decoder_offset, decoder_bytes);
        if (!decoder_) throw std::runtime_error("cannot initialize replay decoder");
        const size_t records_offset = (decoder_offset + decoder_bytes + 15u) & ~size_t{15};
        capacity_ = (ceiling - kFixedAllowance - records_offset) / (2 * record_bytes);
        records_ = memory_.get() + records_offset;
        scratch_ = records_ + capacity_ * record_bytes;
    }
    static void Check(size_t result) {
        if (ZSTD_isError(result)) throw std::runtime_error(ZSTD_getErrorName(result));
    }
    static void ReadExact(int fd, uint8_t* out, size_t bytes, size_t offset) {
        size_t done = 0;
        while (done < bytes) {
            const auto result = storage::pread(fd, out + done, bytes - done, offset + done);
            if (result < 0 && errno == EINTR) continue;
            if (result <= 0) throw std::runtime_error("short replay witness read");
            done += static_cast<size_t>(result);
        }
    }
    ReplayWorkers& workers_;
    std::unique_ptr<uint8_t, decltype(&std::free)> memory_{nullptr, &std::free};
    uint8_t *input_ = nullptr, *output_ = nullptr;
    ZSTD_DStream* decoder_ = nullptr;
    uint8_t *records_ = nullptr, *scratch_ = nullptr;
    size_t capacity_ = 0, memory_ceiling_ = 0, record_bytes_ = 0;
};

} // namespace axiom::detail
