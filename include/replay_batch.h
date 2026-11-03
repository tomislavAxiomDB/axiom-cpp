#pragma once

#include "storage_io.h"
#ifndef ZSTD_STATIC_LINKING_ONLY
#define ZSTD_STATIC_LINKING_ONLY
#endif
#include <zstd.h>

#include <algorithm>
#include <array>
#include <vector>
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

// Replay runs while the database opens, before any foreground or background
// work, so it uses one lane per hardware thread (caller plus helpers). Every
// lane's buffers come out of the same bounded replay workspace ceiling, so
// more lanes never add memory; per-lane bookkeeping scales with cores only.
// A failed lane never skips the completion barrier or outlives its captures.
class ReplayWorkers {
public:
    static size_t DefaultLanes() {
        return std::max<size_t>(1, std::thread::hardware_concurrency());
    }
    explicit ReplayWorkers(size_t lanes = DefaultLanes()) : lanes_(lanes) {
        if (lanes_ == 0) throw std::invalid_argument("invalid replay lane count");
        threads_.reserve(lanes_ - 1);
        try {
            for (size_t lane = 1; lane < lanes_; ++lane)
                threads_.emplace_back([this, lane] { Worker(lane); });
        } catch (...) { Stop(); throw; }
    }
    ~ReplayWorkers() { Stop(); }
    size_t lanes() const { return lanes_; }
    ReplayWorkers(const ReplayWorkers&) = delete;

    template<class Work> void Run(Work&& work) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            work_ = std::forward<Work>(work);
            error_ = nullptr;
            pending_ = lanes_ - 1;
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
    const size_t lanes_;
    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable ready_, finished_;
    std::function<void(size_t)> work_;
    std::exception_ptr error_;
    uint64_t generation_ = 0;
    size_t pending_ = 0;
    bool stop_ = false;
};

// Validation borrows the configured memtable pipeline, with the legacy
// two-file-buffer ceiling as its minimum. Once the physical population is
// known, construction also borrows one bit per recovered physical route.
// Validation decoders and construction staging never overlap in lifetime.
// Construction readers may borrow idle sort scratch until their drain barrier;
// all workspace is released before normal memtable operation.
class ReplayBatchWorkspace {
    struct ReadBuffers {
        uint8_t* input = nullptr;
        uint8_t* output = nullptr;
        ZSTD_DStream* decoder = nullptr;
        size_t input_bytes = 0;
    };
public:
    static constexpr size_t kMaxFileBytes = 64u << 20;
    static constexpr size_t kMemoryCeiling = 2 * kMaxFileBytes + (4u << 20);
    static constexpr size_t kFixedAllowance = 1u << 20;
    static constexpr size_t kInputBytes = 4u << 20;
    // One file reader's input span: kInputBytes over the original four lanes.
    // The workspace ceiling, not the lane count, limits how many readers run.
    static constexpr size_t kLaneInputBytes = kInputBytes / 4;
    static constexpr size_t kOutputBytes = 128u << 10;
    static constexpr size_t kAlignment = 4096;

    explicit ReplayBatchWorkspace(ReplayWorkers& workers)
        : workers_(workers), validation_buffers_(workers.lanes()), input_buffers_(workers.lanes()) {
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
        if (validation_lanes_ != 0) throw std::logic_error("validation still owns replay workspace");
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
        return (capacity_ * record_bytes_ / workers_.lanes()) & ~size_t{63};
    }
    uint8_t* merge_buffer(size_t lane) {
        if (input_lanes_ != 0) throw std::logic_error("input readers still own sort scratch");
        return scratch_ + lane * merge_bytes();
    }

    // Validation borrows only the configured pipeline before the route count
    // is known. Decoder count follows its actual bounded workspace cost; no
    // route staging is live concurrently. Each file keeps the established
    // per-lane input size and the existing worker limit.
    static size_t ValidationMemoryBytes(size_t lanes) {
        if (lanes == 0) throw std::invalid_argument("invalid replay validation lane count");
        return std::max(kMemoryCeiling, kFixedAllowance +
            lanes * ReaderStride(kLaneInputBytes));
    }
    void PrepareValidation(size_t pipeline_bytes) {
        Configure(Budget(pipeline_bytes, 0), sizeof(ReplayBatchRecord));
        const size_t input_bytes = kLaneInputBytes;
        const size_t stride = ReaderStride(input_bytes);
        validation_lanes_ = std::min(workers_.lanes(),
            (memory_ceiling_ - kFixedAllowance) / stride);
        if (validation_lanes_ == 0) throw std::logic_error("no replay decoder fits");
        for (size_t lane = 0; lane < validation_lanes_; ++lane) {
            auto* input = memory_.get() + lane * stride;
            auto* output = input + input_bytes;
            auto* decoder = ZSTD_initStaticDStream(output + kOutputBytes, DecoderBytes());
            if (!decoder) throw std::runtime_error("cannot initialize replay validation decoder");
            validation_buffers_[lane] = {input, output, decoder, input_bytes};
        }
    }
    size_t validation_lanes() const { return validation_lanes_; }
    template<class Visit>
    void ReadFileOnLane(size_t lane, const std::string& path, size_t compressed_bytes,
                        uint32_t minimum_bits, Visit&& visit) {
        if (lane >= validation_lanes_) throw std::logic_error("inactive replay validation lane");
        ReadFileImpl(path, compressed_bytes, minimum_bits, std::forward<Visit>(visit),
                     validation_buffers_[lane], false);
    }

    static size_t ParallelInputMemoryBytes(size_t lanes) {
        if (lanes == 0) throw std::invalid_argument("invalid replay input lane count");
        // Fund both radix halves from the existing loan. The idle half must
        // fit the extra decoders even at its worst direct-I/O alignment.
        const size_t scratch = ((lanes - 1) * ReaderStride(kLaneInputBytes) +
            2 * (kAlignment - 1)) & ~(kAlignment - 1);
        return std::max(kMemoryCeiling, kFixedAllowance + RecordsOffset() + 2 * scratch);
    }
    template<class Work> size_t RunFileReaders(Work&& work) {
        if (validation_lanes_ != 0 || input_lanes_ != 0)
            throw std::logic_error("replay workspace already has active readers");
        const size_t input_bytes = kLaneInputBytes;
        const size_t stride = ReaderStride(input_bytes);
        const size_t padding = (kAlignment -
            (reinterpret_cast<uintptr_t>(scratch_) & (kAlignment - 1))) & (kAlignment - 1);
        const size_t scratch_bytes = capacity_ * record_bytes_;
        const size_t additional = scratch_bytes < padding ? 0 :
            std::min(workers_.lanes() - 1, (scratch_bytes - padding) / stride);
        const size_t lanes = 1 + additional;
        input_buffers_[0] = {input_, output_, decoder_, input_bytes};
        for (size_t lane = 1; lane < lanes; ++lane) {
            auto* input = scratch_ + padding + (lane - 1) * stride;
            auto* output = input + input_bytes;
            auto* decoder = ZSTD_initStaticDStream(output + kOutputBytes, DecoderBytes());
            if (!decoder) throw std::runtime_error("cannot initialize replay input decoder");
            input_buffers_[lane] = {input, output, decoder, input_bytes};
        }
        input_lanes_ = lanes;
        try {
            workers_.Run([&](size_t lane) { if (lane < lanes) work(lane, lanes); });
        } catch (...) {
            // Run has drained every lane before decoder bytes become scratch.
            input_lanes_ = 0;
            std::fill(input_buffers_.begin(), input_buffers_.end(), ReadBuffers{});
            throw;
        }
        input_lanes_ = 0;
        std::fill(input_buffers_.begin(), input_buffers_.end(), ReadBuffers{});
        return lanes;
    }
    template<class Visit>
    void ReadFileOnInputLane(size_t lane, const std::string& path, size_t compressed_bytes,
                             uint32_t minimum_bits, Visit&& visit) {
        if (lane >= input_lanes_) throw std::logic_error("inactive replay input lane");
        ReadFileImpl(path, compressed_bytes, minimum_bits, std::forward<Visit>(visit),
                     input_buffers_[lane], false);
    }

    // Construction retains the existing parallel positional-read barrier, so
    // its record callback can safely reuse all workers for sort and apply.
    template<class Visit>
    void ReadFile(const std::string& path, size_t compressed_bytes,
                  uint32_t minimum_bits, Visit&& visit) {
        if (validation_lanes_ != 0) throw std::logic_error("validation still owns replay workspace");
        if (input_lanes_ != 0) throw std::logic_error("parallel input still owns replay decoder");
        ReadFileImpl(path, compressed_bytes, minimum_bits, std::forward<Visit>(visit),
                     {input_, output_, decoder_, kInputBytes}, true);
    }

private:
    template<class Visit>
    void ReadFileImpl(const std::string& path, size_t compressed_bytes,
                      uint32_t minimum_bits, Visit&& visit,
                      const ReadBuffers& buffers, bool parallel_reads) {
        auto* input_data = buffers.input;
        auto* output_data = buffers.output;
        auto* decoder = buffers.decoder;
        if (compressed_bytes == 0 || compressed_bytes > kMaxFileBytes)
            throw std::runtime_error("invalid replay witness size");
        struct Descriptor {
            int value;
            ~Descriptor() { if (value >= 0) storage::close(value); }
        } fd{storage::open(path.c_str(), O_RDONLY)};
        if (fd.value < 0) throw std::runtime_error("cannot open replay witness: " + path);
        Check(ZSTD_DCtx_reset(decoder, ZSTD_reset_session_only));
        Check(ZSTD_DCtx_setParameter(decoder, ZSTD_d_windowLogMax, 26));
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
        for (size_t offset = 0; offset < compressed_bytes; offset += buffers.input_bytes) {
            const size_t size = std::min(buffers.input_bytes, compressed_bytes - offset);
            // Aligned spans: direct I/O needs aligned offsets for any lane count.
            const size_t span = ((buffers.input_bytes + workers_.lanes() - 1) / workers_.lanes() +
                                 kAlignment - 1) & ~(kAlignment - 1);
            const auto read_lane = [&](size_t lane) {
                const size_t begin = lane * span;
                if (begin >= size) return;
                const size_t bytes = std::min(span, size - begin);
                const size_t aligned = bytes & ~(kAlignment - 1);
                ReadExact(fd.value, input_data + begin, aligned, offset + begin);
                ReadExact(fd.value, input_data + begin + aligned, bytes - aligned,
                          offset + begin + aligned);
            };
            if (parallel_reads) workers_.Run(read_lane);
            else {
                // One existing per-lane input span, one independent file and
                // decoder. No shared file offset or nested executor barrier.
                const size_t aligned = size & ~(kAlignment - 1);
                ReadExact(fd.value, input_data, aligned, offset);
                ReadExact(fd.value, input_data + aligned, size - aligned, offset + aligned);
            }
            if (offset == 0) {
                expected = ZSTD_getFrameContentSize(input_data, size);
                if (expected == ZSTD_CONTENTSIZE_ERROR || expected == ZSTD_CONTENTSIZE_UNKNOWN ||
                    expected > kMaxFileBytes)
                    throw std::runtime_error("invalid replay compressed frame");
            }
            ZSTD_inBuffer input{input_data, size, 0};
            do {
                ZSTD_outBuffer output{output_data, kOutputBytes, 0};
                remaining = ZSTD_decompressStream(decoder, &output, &input);
                Check(remaining);
                decoded += output.pos;
                if (decoded > expected) throw std::runtime_error("replay witness expanded past its bound");
                parse(output_data, output.pos);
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

public:
    // Replay fills files in durable ordinal order, so their boundaries are
    // already known from validation. Reverse whole file groups with one bulk
    // copy, preserving order inside each group, then stably radix-sort slots.
    // This removes the per-record histogram/scatter passes for file ordinals.
    // Metadata is read from the existing file table; no additional workspace.
    template<class Record, class SlotKey, class FileSize>
    void SortGroupedFiles(size_t count, const SlotKey& slot_key,
                          size_t first_file, uint64_t first_offset,
                          size_t file_count, const FileSize& file_size) {
        if (input_lanes_ != 0) throw std::logic_error("input readers still own sort scratch");
        if (count > capacity_) throw std::runtime_error("replay batch overflow");
        if (count < 2) return;
        const auto* source = Records<Record>();
        auto* destination = reinterpret_cast<Record*>(scratch_);
        workers_.Run([&](size_t lane) {
            const size_t lane_begin = count * lane / workers_.lanes();
            const size_t lane_end = count * (lane + 1) / workers_.lanes();
            size_t begin = 0;
            for (size_t file = first_file; begin < count; ++file) {
                if (file >= file_count) throw std::runtime_error("replay file groups underrun");
                const uint64_t size = file_size(file);
                const uint64_t skipped = file == first_file ? first_offset : 0;
                if (skipped > size) throw std::runtime_error("replay file group offset overflow");
                const size_t end = begin + static_cast<size_t>(
                    std::min<uint64_t>(count - begin, size - skipped));
                const size_t from = std::max(begin, lane_begin);
                const size_t to = std::min(end, lane_end);
                if (from < to)
                    std::memcpy(destination + (count - end) + (from - begin),
                                source + from, (to - from) * sizeof(Record));
                begin = end;
            }
        });
        std::swap(records_, scratch_);
        // File order is now descending. Equal-slot stability preserves it,
        // so a constant secondary key intentionally performs no file passes.
        Sort<Record>(count, slot_key, [](const Record&) { return uint32_t{0}; });
    }

    // Stable LSD radix: slot ascending, durable file ordinal descending.
    // Per-lane prefix sums preserve input order without atomics in the scatter.
    template<class SlotKey> void Sort(size_t count, const SlotKey& slot_key) {
        Sort<ReplayBatchRecord>(count, slot_key, [](const auto& record) { return record.file; });
    }
    template<class Record, class SlotKey, class FileKey>
    void Sort(size_t count, const SlotKey& slot_key, const FileKey& file_key) {
        if (input_lanes_ != 0) throw std::logic_error("input readers still own sort scratch");
        if (count > capacity_) throw std::runtime_error("replay batch overflow");
        if (count < 2) return;
        Record* source = Records<Record>();
        Record* destination = reinterpret_cast<Record*>(scratch_);
        const size_t lanes = workers_.lanes();
        std::vector<uint64_t> slot_difference(lanes);
        std::vector<uint32_t> file_difference(lanes);
        const uint64_t first_slot = slot_key(source[0]);
        const uint32_t first_file = file_key(source[0]);
        workers_.Run([&](size_t lane) {
            // Publish once after the local reduction. Writing the adjacent
            // lane cells per record creates cache-line contention and also
            // prevents the compiler from keeping the reduction in registers.
            uint64_t slots = 0;
            uint32_t files = 0;
            for (size_t i = count * lane / lanes;
                 i < count * (lane + 1) / lanes; ++i) {
                slots |= first_slot ^ slot_key(source[i]);
                files |= first_file ^ file_key(source[i]);
            }
            slot_difference[lane] = slots;
            file_difference[lane] = files;
        });
        for (size_t lane = 1; lane < lanes; ++lane) {
            slot_difference[0] |= slot_difference[lane];
            file_difference[0] |= file_difference[lane];
        }
        std::vector<std::array<size_t, 256>> counts(lanes);
        auto pass = [&](auto&& key) {
            workers_.Run([&](size_t lane) {
                counts[lane].fill(0);
                for (size_t i = count * lane / lanes;
                     i < count * (lane + 1) / lanes; ++i)
                    ++counts[lane][key(source[i])];
            });
            size_t offset = 0;
            for (size_t key = 0; key < 256; ++key)
                for (size_t lane = 0; lane < lanes; ++lane) {
                    const size_t size = counts[lane][key];
                    counts[lane][key] = offset;
                    offset += size;
                }
            workers_.Run([&](size_t lane) {
                for (size_t i = count * lane / lanes;
                     i < count * (lane + 1) / lanes; ++i)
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
    static size_t DecoderBytes() {
        const size_t bytes = ZSTD_estimateDStreamSize(kMaxFileBytes);
        if (ZSTD_isError(bytes) || bytes > kMaxFileBytes + (2u << 20))
            throw std::runtime_error("unbounded replay decoder workspace");
        return bytes;
    }
    static size_t ReaderStride(size_t input_bytes) {
        return (input_bytes + kOutputBytes + DecoderBytes() + kAlignment - 1) & ~(kAlignment - 1);
    }
    static size_t RecordsOffset() {
        return (kInputBytes + kOutputBytes + DecoderBytes() + 15u) & ~size_t{15};
    }
    void Configure(size_t ceiling, size_t record_bytes) {
        if (input_lanes_ != 0) throw std::logic_error("cannot resize active replay readers");
        if (ceiling < kMemoryCeiling) throw std::invalid_argument("replay workspace below decoder bound");
        // Validation has drained its decoder before reconfiguration. Release
        // its allocation BEFORE acquiring the larger startup loan.
        memory_.reset();
        decoder_ = nullptr;
        validation_lanes_ = 0;
        std::fill(validation_buffers_.begin(), validation_buffers_.end(), ReadBuffers{});
        void* memory = nullptr;
        if (posix_memalign(&memory, kAlignment, ceiling - kFixedAllowance) != 0)
            throw std::bad_alloc();
        memory_.reset(static_cast<uint8_t*>(memory));
        memory_ceiling_ = ceiling;
        record_bytes_ = record_bytes;
        input_ = memory_.get();
        output_ = input_ + kInputBytes;
        const size_t decoder_offset = kInputBytes + kOutputBytes;
        const size_t decoder_bytes = DecoderBytes();
        decoder_ = ZSTD_initStaticDStream(memory_.get() + decoder_offset, decoder_bytes);
        if (!decoder_) throw std::runtime_error("cannot initialize replay decoder");
        const size_t records_offset = RecordsOffset();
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
    std::vector<ReadBuffers> validation_buffers_;
    size_t validation_lanes_ = 0;
    std::vector<ReadBuffers> input_buffers_;
    size_t input_lanes_ = 0;
};

} // namespace axiom::detail
