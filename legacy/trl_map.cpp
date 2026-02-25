#include "trl_map.h"
#include <chrono>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <thread>
#include <vector>
#include <iostream>
#include <iomanip>
#include <cassert>
#include <fcntl.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iterator>
#include <cinttypes>
#include <cerrno>

// Define XXH_INLINE_ALL to use xxhash as header-only
#define XXH_INLINE_ALL
#include <xxh3.h>

// Helper function to count set bits in a byte (popcount)
static inline int PopCount8(uint8_t b) {
    return __builtin_popcount(b);
}

// Helper function to round up to nearest multiple of 16
static inline size_t RoundUpTo16(size_t size) {
    return (size + 15) & ~15;
}

// Helper function to round up to nearest multiple of 4
static inline uint32_t RoundUpTo4(uint32_t count) {
    return (count + 3) & ~3;
}

// Helper function to calculate byte allocation size from element count and bits per entry
static inline size_t CalculateAllocationSize(uint32_t elementCount, uint32_t bitsPerEntry) {
    uint32_t capElementCount = RoundUpTo4(elementCount);
    return (capElementCount * bitsPerEntry + 7) / 8;
}

// Helper function to read big-endian uint16
static inline uint16_t ReadUint16BE(const uint8_t* data) {
    return (static_cast<uint16_t>(data[0]) << 8) | static_cast<uint16_t>(data[1]);
}

// Helper function to write big-endian uint16
static inline void WriteUint16BE(uint8_t* data, uint16_t value) {
    data[0] = static_cast<uint8_t>(value >> 8);
    data[1] = static_cast<uint8_t>(value & 0xFF);
}

// Chunk serialization: [chunk_idx:8 LE][bits_per_entry:1][element_count:4 LE][bitmap:128][payload]
constexpr size_t TRLMAP_CHUNK_HEADER_SIZE = 8 + 1 + 4;
constexpr size_t TRLMAP_CHUNK_BITMAP_BYTES = 1024 / 8;  // 128

// Checkpoint file: version 1 header 21 bytes, then batches (9-byte prefix + k chunk records).
constexpr uint16_t CHECKPOINT_VERSION = 1;
constexpr size_t CHECKPOINT_HEADER_SIZE = 21;
constexpr size_t CHECKPOINT_BATCH_PREFIX_SIZE = 9;
constexpr size_t CHECKPOINT_LAST_ID_OFFSET = 10;

static inline void WriteUint64LE(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; i++) { p[i] = static_cast<uint8_t>(v >> (i * 8)); }
}
static inline void WriteUint32LE(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) { p[i] = static_cast<uint8_t>(v >> (i * 8)); }
}
static inline void WriteUint16LE(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8);
}
static inline uint64_t ReadUint64LE(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) { v |= static_cast<uint64_t>(p[i]) << (i * 8); }
    return v;
}
static inline uint32_t ReadUint32LE(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) { v |= static_cast<uint32_t>(p[i]) << (i * 8); }
    return v;
}
static inline uint16_t ReadUint16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

namespace axiom {

TRLMap::TRLMap(uint64_t bitSpaceSize, uint8_t lookaheadBits, uint8_t valueBits,
               size_t persistenceWriterCount)
    : numChunks_(bitSpaceSize / 1024),
    // : numChunks_(bitSpaceSize / 256),
      bitSpaceSize_(bitSpaceSize),
      bitSpacePower_(static_cast<uint64_t>(std::log2(static_cast<double>(bitSpaceSize)))),
      lookaheadConsumed_(0),
      lookaheadBits_(lookaheadBits),
      valueBits_(valueBits),
      bitsPerEntry_(2 + lookaheadBits + valueBits),
      persistence_sequence_(1),  // 0 reserved for bootstrap .chk; first L0 log is 1.log
      persistence_writer_count_(persistenceWriterCount),
      persistence_sem_count_(persistenceWriterCount) {
    // Allocate global bitmap
    bitmapSize_ = bitSpaceSize / 8;
    bitmap_ = static_cast<uint8_t*>(std::malloc(bitmapSize_));
    if (bitmap_ == nullptr) {
        // Handle allocation failure
        return;
    }
    std::memset(bitmap_, 0, bitmapSize_);
    
    // Allocate lock bitmap (one byte per chunk)
    lockBitmap_ = static_cast<std::atomic<uint8_t>*>(std::malloc(sizeof(std::atomic<uint8_t>) * numChunks_));
    if (lockBitmap_ == nullptr) {
        // Handle allocation failure
        std::free(bitmap_);
        bitmap_ = nullptr;
        return;
    }
    // Initialize lock bitmap to 0 (unlocked)
    for (size_t i = 0; i < numChunks_; ++i) {
        new (&lockBitmap_[i]) std::atomic<uint8_t>(0);
    }
    
    // Allocate chunks array
    chunks_ = static_cast<Chunk*>(std::malloc(sizeof(Chunk) * numChunks_));
    if (chunks_ == nullptr) {
        // Handle allocation failure
        // Destruct lock bitmap
        for (size_t i = 0; i < numChunks_; ++i) {
            lockBitmap_[i].~atomic();
        }
        std::free(lockBitmap_);
        lockBitmap_ = nullptr;
        std::free(bitmap_);
        bitmap_ = nullptr;
        return;
    }
    // Construct chunks in place
    for (size_t i = 0; i < numChunks_; ++i) {
        new (&chunks_[i]) Chunk();
    }
    
    // Generate continuation bit mask vector for fast scanning
    GenerateContinuationBitMask();
}

TRLMap::~TRLMap() {
    checkpoint_stop_.store(true);
    if (checkpoint_thread_.joinable()) {
        checkpoint_thread_.join();
    }
    if (chunks_ != nullptr) {
        // Destruct chunks
        for (size_t i = 0; i < numChunks_; ++i) {
            chunks_[i].~Chunk();
        }
        std::free(chunks_);
    }
    if (lockBitmap_ != nullptr) {
        // Destruct lock bitmap
        for (size_t i = 0; i < numChunks_; ++i) {
            lockBitmap_[i].~atomic();
        }
        std::free(lockBitmap_);
    }
    if (bitmap_ != nullptr) {
        std::free(bitmap_);
    }
}

uint64_t TRLMap::ChunkIndex(uint64_t hash) {
    return hash >> 10;
}

uint64_t TRLMap::BitOffset(uint64_t hash) {
    return hash & 0x3FF;
}

uint64_t TRLMap::HashKey(const uint8_t* key, size_t keyLen) const {
    // Use XXH3_64bits for fast, high-quality hashing
    return XXH3_64bits(key, keyLen);
}

// Helper function to compute GCD (Greatest Common Divisor)
static uint64_t GCD(uint64_t a, uint64_t b) {
    while (b != 0) {
        uint64_t temp = b;
        b = a % b;
        a = temp;
    }
    return a;
}

uint64_t TRLMap::LCM(uint64_t a, uint64_t b) {
    return (a / GCD(a, b)) * b;
}

void TRLMap::GenerateContinuationBitMask() {
    // Calculate bitsPerEntry: [continuation_bit][lookahead_bits][value_bits][lookahead_consumed_bit]
    uint32_t bitsPerEntry = 2 +lookaheadBits_ + valueBits_;
    
    // Compute LCM of bitsPerEntry and 64 to find the repeating period
    uint64_t lcm = LCM(static_cast<uint64_t>(bitsPerEntry), 64);
    
    // Number of uint64_t entries needed
    size_t numUint64Entries = lcm / 64;
    
    // Allocate vector of uint64_t directly
    continuationBitMask_.resize(numUint64Entries, 0);
    
    // Cast to uint8_t* to fill the bits
    uint8_t* maskBytes = reinterpret_cast<uint8_t*>(continuationBitMask_.data());
    size_t maskSizeBytes = numUint64Entries * 8;
    
    // Mark continuation bit positions: 0, bitsPerEntry, 2*bitsPerEntry, ...
    for (uint64_t pos = 0; pos < lcm; pos += bitsPerEntry) {
        size_t byteIdx = pos / 8;
        size_t bitIdx = pos % 8;
        if (byteIdx < maskSizeBytes) {
            maskBytes[byteIdx] |= (1 << bitIdx);
        }
    }
}

void TRLMap::LockChunk(uint64_t chunkIdx) {
    std::cerr << "[LOCK] acquiring chunk " << chunkIdx << "\n";
    // Spinlock: try to acquire lock (CAS from 0 to 1)
    uint8_t expected = 0;
    while (!lockBitmap_[chunkIdx].compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
        expected = 0;
        // Spin with exponential backoff
        int spinCount = 4;
        while (spinCount > 0 && lockBitmap_[chunkIdx].load(std::memory_order_relaxed) != 0) {
            --spinCount;
        }
        if (spinCount == 0) {
            std::this_thread::yield();
        }
    }
}

void TRLMap::UnlockChunk(uint64_t chunkIdx) {
    // Release lock (store 0 with release semantics)
    lockBitmap_[chunkIdx].store(0, std::memory_order_release);
}

uint64_t TRLMap::GetPersistenceSequence() const {
    return persistence_sequence_.load(std::memory_order_acquire);
}

void TRLMap::SetPersistenceSequence(uint64_t seq) {
    persistence_sequence_.store(seq, std::memory_order_release);
}

void TRLMap::AcquireWriterSlot() {
    std::cerr << "[LOCK] acquiring persistence_sem_mutex_ (writer slot)\n";
    std::unique_lock<std::mutex> lock(persistence_sem_mutex_);
    persistence_sem_cv_.wait(lock, [this] { return persistence_sem_count_ > 0; });
    --persistence_sem_count_;
}

void TRLMap::ReleaseWriterSlot() {
    std::cerr << "[LOCK] acquiring persistence_sem_mutex_ (release writer slot)\n";
    std::lock_guard<std::mutex> lock(persistence_sem_mutex_);
    ++persistence_sem_count_;
    persistence_sem_cv_.notify_one();
}

void TRLMap::AcquireAllWriterSlots() {
    std::cerr << "[LOCK] acquiring all writer slots (count=" << persistence_writer_count_ << ")\n";
    for (size_t i = 0; i < persistence_writer_count_; ++i) {
        AcquireWriterSlot();
    }
}

void TRLMap::ReleaseAllWriterSlots() {
    for (size_t i = 0; i < persistence_writer_count_; ++i) {
        ReleaseWriterSlot();
    }
}

void TRLMap::IncrementPersistenceSequence() {
    persistence_sequence_.fetch_add(1, std::memory_order_release);
}

void TRLMap::DecrementPersistenceSequence() {
    persistence_sequence_.fetch_sub(1, std::memory_order_release);
}

// Helper to pack bits into a byte array at a bit offset (used by AppendL0LogEntry and below)
static inline void PackBits(uint8_t* data, size_t bitOffset, uint64_t value, uint32_t numBits) {
    size_t byteIdx = bitOffset / 8;
    size_t bitIdx = bitOffset % 8;
    for (uint32_t i = 0; i < numBits; i++) {
        uint64_t bit = (value >> i) & 1;
        if (bit) {
            data[byteIdx] |= (1 << bitIdx);
        } else {
            data[byteIdx] &= ~(1 << bitIdx);
        }
        bitIdx++;
        if (bitIdx >= 8) {
            bitIdx = 0;
            byteIdx++;
        }
    }
}

void TRLMap::AppendL0LogEntry(uint64_t hash, uint16_t value) {
    if (checkpoint_worker_enabled_.load(std::memory_order_relaxed) &&
        !trlmap_dir_.empty() && !checkpoint_thread_.joinable())
        StartCheckpointWorker();  // auto-start worker on first write when dir is set (no replay was done)
    // Hash bit width: bitSpacePower_ + lookaheadBits_
    uint32_t num_bits = static_cast<uint32_t>(bitSpacePower_) + lookaheadBits_;
    if (num_bits == 0) num_bits = 1;
    if (num_bits > 64) num_bits = 64;
    uint32_t vb = valueBits_;
    if (vb == 0) vb = 1;
    if (vb > 64) vb = 64;
    // Layout: [1 byte: num_bits-1][hash: num_bits bits][value: valueBits_ bits] — value directly after hash
    const size_t payload_bits = num_bits + vb;
    const size_t entry_size = 1 + (payload_bits + 7) / 8;
    {
        std::cerr << "[LOCK] acquiring l0_log_file_mutex_ (AppendL0LogEntry)\n";
        std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
        const size_t old_size = l0_log_buffer_.size();
        l0_log_buffer_.resize(old_size + entry_size);
        uint8_t* p = l0_log_buffer_.data() + old_size;
        p[0] = static_cast<uint8_t>(num_bits - 1);
        // Store high num_bits so slot (high bitSpacePower_) and lookahead can be recovered on replay
        const uint64_t masked_hash = (num_bits >= 64) ? hash : (hash >> (64 - num_bits));
        const uint64_t masked_value = value & ((1ULL << vb) - 1);
        PackBits(p, 8, masked_hash, num_bits);
        PackBits(p, 8 + num_bits, masked_value, vb);
    }
    changes_since_last_checkpoint_.fetch_add(1, std::memory_order_relaxed);
    checkpoint_worker_cv_.notify_one();

    if (internal_l0_flush_enabled_.load(std::memory_order_relaxed)) {
        uint32_t every_n = internal_l0_flush_every_n_.load(std::memory_order_relaxed);
        if (every_n != 0) {
            uint32_t prev = internal_l0_entry_count_.fetch_add(1, std::memory_order_relaxed);
            if (prev + 1 >= every_n) {
                WriteL0LogBuffer();
                internal_l0_entry_count_.store(0, std::memory_order_relaxed);
            }
        }
    }
}

bool TRLMap::WriteL0LogBuffer(bool lock) {
    if (lock) {
        std::cerr << "[LOCK] WriteL0LogBuffer(lock=true) acquiring writer slot\n";
        AcquireWriterSlot();
    }
    if (current_l0_log_fd_ < 0) {
        // IncrementPersistenceSequence();
        // Use current seq for the log file (do not increment first) so the log has seq N and the
        // next checkpoint batches will have seq N+1. Replay then applies log N before chk N+1,
        // avoiding applying an already-checkpointed log entry again.
        if (!trlmap_dir_.empty()) {
            uint64_t seq = GetPersistenceSequence();
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016" PRIx64, seq);
            std::string path = trlmap_dir_ + "/" + std::string(hex) + ".log";
            int new_fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0644);
            if (new_fd >= 0) {
                std::cerr << "[LOCK] acquiring l0_log_file_mutex_ (WriteL0LogBuffer new fd)\n";
                std::lock_guard<std::mutex> l0_mutex_lock(l0_log_file_mutex_);
                current_l0_log_fd_ = new_fd;
                current_l0_log_path_ = path;
                AddL0LogFile(path);
                std::cerr << "[L0] created log file: " << path << " seq=" << seq << "\n";
                // IncrementPersistenceSequence();
            } else {
                std::cerr << "[L0] open failed: path=" << path << " errno=" << errno << " (" << std::strerror(errno) << ")\n";
            }
        } else {
            std::cerr << "[L0] no fd and trlmap_dir_ empty, skip create\n";
        }
    }
    if (current_l0_log_fd_ >= 0 && !l0_log_buffer_.empty()) {
        std::cerr << "[LOCK] acquiring l0_log_file_mutex_ (WriteL0LogBuffer flush)\n";
        std::lock_guard<std::mutex> l0_mutex_lock(l0_log_file_mutex_);
        int write_fd = current_l0_log_fd_;
        if (write_fd >= 0) {
            const uint8_t* p = l0_log_buffer_.data();
            size_t remaining = l0_log_buffer_.size();
            size_t written_total = 0;
            while (remaining > 0) {
                ssize_t n = write(write_fd, p, remaining);
                if (n <= 0) {
                    std::cerr << "[L0] write failed: fd=" << write_fd << " errno=" << errno << " (" << std::strerror(errno) << ") wrote_so_far=" << written_total << " remaining=" << remaining << "\n";
                    if (lock) {
                        ReleaseWriterSlot();
                    }
                    return false;
                }
                p += static_cast<size_t>(n);
                remaining -= static_cast<size_t>(n);
                written_total += static_cast<size_t>(n);
            }
            l0_log_buffer_.clear();
            std::cerr << "[L0] wrote " << written_total << " bytes to log\n";
        }
    }
    if (lock) {
        ReleaseWriterSlot();
    }
    return true;
}

void TRLMap::SetInternalL0Flush(bool enable, uint32_t every_n) {
    internal_l0_flush_enabled_.store(enable, std::memory_order_relaxed);
    internal_l0_flush_every_n_.store(enable ? every_n : 0, std::memory_order_relaxed);
    if (!enable) internal_l0_entry_count_.store(0, std::memory_order_relaxed);
}

// Parse 16-hex stem from TRLMap filename (e.g. "0000000000000001" from ".../0000000000000001.log") for chronological ordering (64-bit).
static uint64_t ParseTrlmapFileNumber(const std::string& path) {
    std::string stem = std::filesystem::path(path).filename().stem().string();
    if (stem.size() != 16) return 0;
    return std::strtoull(stem.c_str(), nullptr, 16);
}

static bool PathLessByNumber(const std::string& a, const std::string& b) {
    return ParseTrlmapFileNumber(a) < ParseTrlmapFileNumber(b);
}

bool TRLMap::FlushL0LogBufferInternal() {
    // L0 log file writing disabled.
    // if (l0_log_buffer_.empty()) return true;
    // if (trlmap_dir_.empty()) return false;
    // AcquireWriterSlot();
    // std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
    // if (current_l0_log_fd_ >= 0) {
    //     bool ok = WriteL0LogBuffer(current_l0_log_fd_);
    //     ReleaseWriterSlot();
    //     return ok;
    // }
    // uint64_t seq = GetPersistenceSequence();
    // char hex[17];
    // std::snprintf(hex, sizeof(hex), "%016" PRIx64, seq);
    // std::string path = trlmap_dir_ + "/" + std::string(hex) + ".log";
    // int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_SYNC, 0644);
    // if (fd < 0) {
    //     ReleaseWriterSlot();
    //     return false;
    // }
    // uint8_t seq_buf[8];
    // WriteUint64LE(seq_buf, seq);
    // ssize_t nw = write(fd, seq_buf, 8);
    // std::error_code ec;
    // if (nw != 8) {
    //     close(fd);
    //     std::filesystem::remove(path, ec);
    //     ReleaseWriterSlot();
    //     return false;
    // }
    // bool ok = WriteL0LogBuffer(fd);
    // if (!ok) {
    //     close(fd);
    //     std::filesystem::remove(path, ec);
    //     ReleaseWriterSlot();
    //     return false;
    // }
    // current_l0_log_fd_ = fd;
    // current_l0_log_path_ = path;
    // AddL0LogFile(path);
    // ReleaseWriterSlot();
    // std::cerr << "[L0] new .log file created: " << path << " (seq=" << seq << ")\n";
    return true;
}

void TRLMap::FlushAndCloseCurrentL0LogFile() {
    // L0 log file writing disabled.
    // AcquireWriterSlot();
    // std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
    // if (current_l0_log_fd_ < 0) {
    //     ReleaseWriterSlot();
    //     return;
    // }
    // WriteL0LogBuffer(current_l0_log_fd_);
    // close(current_l0_log_fd_);
    // current_l0_log_fd_ = -1;
    // current_l0_log_path_.clear();
    // ReleaseWriterSlot();
}

void TRLMap::FlushAndCloseCurrentL0LogFile(uint64_t run_start_seq) {
    // L0 log file writing disabled.
    (void)run_start_seq;
    // AcquireWriterSlot();
    // std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
    // if (current_l0_log_fd_ < 0) {
    //     ReleaseWriterSlot();
    //     return;
    // }
    // bool migrated = false;
    // if (!l0_log_buffer_.empty() && !current_l0_log_path_.empty()) {
    //     uint64_t current_num = ParseTrlmapFileNumber(current_l0_log_path_);
    //     if (current_num < run_start_seq) {
    //         uint64_t next_num = 0;
    //         { ... }
    //         if (fd >= 0) { ... WriteL0LogBuffer(fd); AddL0LogFile(path); migrated = true; }
    //     }
    // }
    // if (!migrated) WriteL0LogBuffer(current_l0_log_fd_);
    // close(current_l0_log_fd_);
    // current_l0_log_fd_ = -1;
    // current_l0_log_path_.clear();
    // ReleaseWriterSlot();
}

void TRLMap::OpenNewL0LogFileAtEndOfCheckpoint() {
    // L0 log file writing disabled. (was no-op: next flush would create new file when needed)
}

void TRLMap::LoadFileList(const std::string& trlmap_dir) {
    trlmap_dir_ = trlmap_dir;
    std::string highest_chk_path;
    {
        std::cerr << "[LOCK] acquiring file_list_mutex_ (LoadFileList)\n";
        std::lock_guard<std::mutex> lock(file_list_mutex_);
        l0_log_files_.clear();
        compaction_log_files_.clear();
        checkpoint_files_.clear();
        std::error_code ec;
        std::filesystem::create_directories(trlmap_dir, ec);
        if (!std::filesystem::is_directory(trlmap_dir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(trlmap_dir, ec)) {
            if (ec || !entry.is_regular_file(ec)) continue;
            std::string path = entry.path().string();
            std::string ext = entry.path().extension().string();
            if (ext == ".log") l0_log_files_.push_back(path);
            else if (ext == ".cmp") compaction_log_files_.push_back(path);
            else if (ext == ".chk") checkpoint_files_.push_back(path);
        }
        std::sort(l0_log_files_.begin(), l0_log_files_.end(), PathLessByNumber);
        std::sort(compaction_log_files_.begin(), compaction_log_files_.end(), PathLessByNumber);
        std::sort(checkpoint_files_.begin(), checkpoint_files_.end(), PathLessByNumber);
        if (!checkpoint_files_.empty())
            highest_chk_path = checkpoint_files_.back();
    }
    // Determine checkpoint resume state from highest-seq .chk (no lock during file read).
    checkpoint_next_chunk_idx_ = 0;
    checkpoint_run_start_seq_ = 0;
    if (!highest_chk_path.empty()) {
        CheckpointResumeState state;
        if (InspectCheckpointFile(highest_chk_path, state)) {
            if (state.complete) {
                checkpoint_next_chunk_idx_ = 0;
                checkpoint_run_start_seq_ = 0;
            } else {
                checkpoint_next_chunk_idx_ = state.nextChunkIdx;
                checkpoint_run_start_seq_ = state.run_start_seq;
            }
        }
    }
}

void TRLMap::AddL0LogFile(const std::string& path) {
    // L0 log file writing disabled; no new log files to register.
    (void)path;
    // std::lock_guard<std::mutex> lock(file_list_mutex_);
    // auto it = std::lower_bound(l0_log_files_.begin(), l0_log_files_.end(), path, PathLessByNumber);
    // l0_log_files_.insert(it, path);
}

void TRLMap::AddCompactionLogFile(const std::string& path) {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (AddCompactionLogFile)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    auto it = std::lower_bound(compaction_log_files_.begin(), compaction_log_files_.end(), path, PathLessByNumber);
    compaction_log_files_.insert(it, path);
}

void TRLMap::AddCheckpointFile(const std::string& path) {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (AddCheckpointFile)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    auto it = std::lower_bound(checkpoint_files_.begin(), checkpoint_files_.end(), path, PathLessByNumber);
    checkpoint_files_.insert(it, path);
}

void TRLMap::RemoveFile(const std::string& path) {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (RemoveFile)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    auto erase_from = [&path](std::vector<std::string>& vec) {
        auto it = std::find(vec.begin(), vec.end(), path);
        if (it != vec.end()) vec.erase(it);
    };
    erase_from(l0_log_files_);
    erase_from(compaction_log_files_);
    erase_from(checkpoint_files_);
}

std::vector<std::string> TRLMap::GetL0LogFiles() const {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (GetL0LogFiles)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    return l0_log_files_;
}

std::vector<std::string> TRLMap::GetCompactionLogFiles() const {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (GetCompactionLogFiles)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    return compaction_log_files_;
}

std::vector<std::string> TRLMap::GetCheckpointFiles() const {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (GetCheckpointFiles)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    return checkpoint_files_;
}

void TRLMap::ClearCheckpointBuffer() {
    checkpoint_buffer_.clear();
}

void TRLMap::AppendToCheckpointBuffer(const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0) return;
    checkpoint_buffer_.insert(checkpoint_buffer_.end(), data, data + size);
}

const uint8_t* TRLMap::GetCheckpointBufferData() const {
    return checkpoint_buffer_.empty() ? nullptr : checkpoint_buffer_.data();
}

size_t TRLMap::GetCheckpointBufferSize() const {
    return checkpoint_buffer_.size();
}

void TRLMap::RunOneCheckpointRunForTest() {
    RunOneCheckpointRun();
}

void TRLMap::FlushL0LogBufferForTest() {
    WriteL0LogBuffer();
}

void TRLMap::CloseCurrentL0LogFileForTest() {
    std::cerr << "[LOCK] acquiring l0_log_file_mutex_ (CloseCurrentL0LogFileForTest)\n";
    std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
    if (current_l0_log_fd_ >= 0) {
        close(current_l0_log_fd_);
        current_l0_log_fd_ = -1;
        current_l0_log_path_.clear();
    }
}

void TRLMap::SetCheckpointMaxChunksPerBatch(uint32_t max_k) {
    checkpoint_max_chunks_per_batch_ = (max_k == 0) ? 256 : max_k;
}

void TRLMap::SetCheckpointWorkerEnabled(bool enabled) {
    checkpoint_worker_enabled_.store(enabled, std::memory_order_release);
}

void TRLMap::StartCheckpointWorker() {
    if (!checkpoint_worker_enabled_.load(std::memory_order_acquire)) return;
    std::cerr << "[LOCK] acquiring checkpoint_start_mutex_\n";
    std::lock_guard<std::mutex> start_lock(checkpoint_start_mutex_);
    if (checkpoint_thread_.joinable()) return;  // already running
    if (trlmap_dir_.empty()) {
        std::cerr << "[CheckpointWorker] not started: trlmap_dir_ is empty\n";
        return;
    }
    checkpoint_stop_.store(false);
    checkpoint_thread_ = std::thread(&TRLMap::CheckpointThreadLoop, this);
    std::cerr << "[CheckpointWorker] thread started (threshold=bitSpaceSize/10=" << (bitSpaceSize_ / 10) << ")\n";
}

void TRLMap::StopCheckpointWorker() {
    checkpoint_stop_.store(true);
    if (checkpoint_thread_.joinable()) {
        checkpoint_thread_.join();
    }
}

void TRLMap::CheckpointThreadLoop() {
    const uint64_t threshold = bitSpaceSize_ / 10;
    if (threshold == 0) {
        std::cerr << "[CheckpointWorker] loop exiting: threshold=0\n";
        return;
    }
    std::cerr << "[CheckpointWorker] loop running (threshold=" << threshold << ")\n";
    std::cerr << "[LOCK] acquiring checkpoint_worker_mutex_ (CheckpointThreadLoop)\n";
    std::unique_lock<std::mutex> lock(checkpoint_worker_mutex_);
    while (!checkpoint_stop_.load(std::memory_order_relaxed)) {
        bool resume_pending = (checkpoint_next_chunk_idx_ > 0 && checkpoint_next_chunk_idx_ < numChunks_);
        uint64_t changes = changes_since_last_checkpoint_.load(std::memory_order_acquire);
        bool should_run = (changes >= threshold) || resume_pending;
        if (should_run) {
            changes_since_last_checkpoint_.store(0, std::memory_order_release);
            lock.unlock();
            RunOneCheckpointRun();
            std::cerr << "[LOCK] acquiring checkpoint_worker_mutex_ (CheckpointThreadLoop re-lock)\n";
            lock.lock();
        }
        checkpoint_worker_cv_.wait_for(lock, std::chrono::milliseconds(1), [this, threshold] {
            if (checkpoint_stop_.load(std::memory_order_relaxed)) return true;
            if (changes_since_last_checkpoint_.load(std::memory_order_acquire) >= threshold) return true;
            return (checkpoint_next_chunk_idx_ > 0 && checkpoint_next_chunk_idx_ < numChunks_);
        });
    }
}

std::string TRLMap::GetHighestSeqCheckpointPath() const {
    std::cerr << "[LOCK] acquiring file_list_mutex_ (GetHighestSeqCheckpointPath)\n";
    std::lock_guard<std::mutex> lock(file_list_mutex_);
    if (checkpoint_files_.empty()) return std::string();
    return checkpoint_files_.back();
}

bool TRLMap::InspectCheckpointFile(const std::string& path, CheckpointResumeState& out) const {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    uint8_t header[CHECKPOINT_HEADER_SIZE];
    f.read(reinterpret_cast<char*>(header), CHECKPOINT_HEADER_SIZE);
    if (f.gcount() != static_cast<std::streamsize>(CHECKPOINT_HEADER_SIZE)) return false;
    if (ReadUint16LE(header) != CHECKPOINT_VERSION) return false;
    out.run_start_seq = ReadUint64LE(header + 2);
    uint8_t bitSpacePower = header[18];
    uint64_t numChunks = (1ULL << bitSpacePower) / 1024;

    out.nextChunkIdx = 0;
    out.complete = false;

    uint8_t prefix[CHECKPOINT_BATCH_PREFIX_SIZE];
    while (f.read(reinterpret_cast<char*>(prefix), CHECKPOINT_BATCH_PREFIX_SIZE) &&
           f.gcount() == static_cast<std::streamsize>(CHECKPOINT_BATCH_PREFIX_SIZE)) {
        uint32_t k = static_cast<uint32_t>(prefix[8]) + 1;
        for (uint32_t i = 0; i < k; i++) {
            uint8_t chunkHeader[TRLMAP_CHUNK_HEADER_SIZE];
            if (!f.read(reinterpret_cast<char*>(chunkHeader), TRLMAP_CHUNK_HEADER_SIZE) ||
                f.gcount() != static_cast<std::streamsize>(TRLMAP_CHUNK_HEADER_SIZE)) {
                return true;
            }
            uint64_t chunkIdx = ReadUint64LE(chunkHeader);
            uint32_t bitsPerEntry = chunkHeader[8];
            uint32_t elementCount = ReadUint32LE(chunkHeader + 9);
            size_t payloadBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
            size_t chunkSize = TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + payloadBytes;
            if (!f.ignore(static_cast<std::streamsize>(chunkSize - TRLMAP_CHUNK_HEADER_SIZE))) {
                out.nextChunkIdx = chunkIdx + 1;
                return true;
            }
            out.nextChunkIdx = chunkIdx + 1;
        }
    }
    out.complete = (out.nextChunkIdx >= numChunks);
    return true;
}

void TRLMap::InspectCheckpointFileSeqs(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::cerr << "[InspectChk] cannot open " << path << "\n";
        return;
    }
    uint8_t header[CHECKPOINT_HEADER_SIZE];
    f.read(reinterpret_cast<char*>(header), CHECKPOINT_HEADER_SIZE);
    if (f.gcount() != static_cast<std::streamsize>(CHECKPOINT_HEADER_SIZE)) {
        std::cerr << "[InspectChk] header read short\n";
        return;
    }
    if (ReadUint16LE(header) != CHECKPOINT_VERSION) {
        std::cerr << "[InspectChk] bad version\n";
        return;
    }
    uint64_t run_start_seq = ReadUint64LE(header + 2);
    uint8_t bitSpacePower = header[18];
    uint64_t numChunks = (1ULL << bitSpacePower) / 1024;
    std::cerr << "[InspectChk] " << path << " run_start_seq=" << run_start_seq << " numChunks=" << numChunks << "\n";

    uint8_t prefix[CHECKPOINT_BATCH_PREFIX_SIZE];
    int batch_idx = 0;
    while (f.read(reinterpret_cast<char*>(prefix), CHECKPOINT_BATCH_PREFIX_SIZE) &&
           f.gcount() == static_cast<std::streamsize>(CHECKPOINT_BATCH_PREFIX_SIZE)) {
        uint64_t batch_seq = ReadUint64LE(prefix);
        uint32_t k = static_cast<uint32_t>(prefix[8]) + 1;
        std::cerr << "[InspectChk]   batch[" << batch_idx << "] seq=" << batch_seq << " k=" << k << "\n";
        for (uint32_t i = 0; i < k; i++) {
            uint8_t chunkHeader[TRLMAP_CHUNK_HEADER_SIZE];
            if (!f.read(reinterpret_cast<char*>(chunkHeader), TRLMAP_CHUNK_HEADER_SIZE) ||
                f.gcount() != static_cast<std::streamsize>(TRLMAP_CHUNK_HEADER_SIZE)) {
                return;
            }
            uint64_t chunkIdx = ReadUint64LE(chunkHeader);
            uint32_t bitsPerEntry = chunkHeader[8];
            uint32_t elementCount = ReadUint32LE(chunkHeader + 9);
            size_t payloadBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
            size_t chunkSize = TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + payloadBytes;
            if (!f.ignore(static_cast<std::streamsize>(chunkSize - TRLMAP_CHUNK_HEADER_SIZE))) {
                return;
            }
        }
        batch_idx++;
    }
    std::cerr << "[InspectChk] total batches=" << batch_idx << "\n";
}

// void TRLMap::RunOneCheckpointRun() {
//     // Hold writer slots only for flush/close L0 and (if new run) create .chk + header; then release so Puts can run.
//     AcquireAllWriterSlots();
//     FlushAndCloseCurrentL0LogFile();

//     uint64_t nextChunkIdx = (checkpoint_last_processed_chunk_idx_ < 0)
//         ? 0
//         : static_cast<uint64_t>(checkpoint_last_processed_chunk_idx_ + 1);
//     uint64_t run_start_seq = (nextChunkIdx == 0 && checkpoint_run_start_seq_ == 0)
//         ? GetPersistenceSequence()
//         : checkpoint_run_start_seq_;

//     if (nextChunkIdx == 0 && checkpoint_run_start_seq_ == 0) {
//         if (trlmap_dir_.empty()) {
//             std::cerr << "[RunOneCheckpointRun] trlmap_dir_ is empty, returning without creating file\n";
//             OpenNewL0LogFileAtEndOfCheckpoint();
//             ReleaseAllWriterSlots();
//             return;
//         }
//         std::error_code ec;
//         std::filesystem::create_directories(trlmap_dir_, ec);
//         if (ec) {
//             std::cerr << "[RunOneCheckpointRun] create_directories failed: " << ec.message() << "\n";
//         }
//         char hex[17];
//         std::snprintf(hex, sizeof(hex), "%016" PRIx64, run_start_seq);
//         std::string path = trlmap_dir_ + "/" + std::string(hex) + ".chk";
//         std::cerr << "[RunOneCheckpointRun] creating checkpoint file path=" << path << "\n";
//         AddCheckpointFile(path);
//         std::ofstream out(path, std::ios::binary);
//         if (!out) {
//             std::cerr << "[RunOneCheckpointRun] failed to open " << path << " for write\n";
//             OpenNewL0LogFileAtEndOfCheckpoint();
//             ReleaseAllWriterSlots();
//             return;
//         }
//         checkpoint_run_start_seq_ = run_start_seq;
//         uint8_t header[CHECKPOINT_HEADER_SIZE];
//         WriteUint16LE(header + 0, CHECKPOINT_VERSION);
//         WriteUint64LE(header + 2, run_start_seq);
//         WriteUint64LE(header + 10, run_start_seq);
//         header[18] = static_cast<uint8_t>(bitSpacePower_);
//         header[19] = lookaheadBits_;
//         header[20] = valueBits_;
//         out.write(reinterpret_cast<const char*>(header), CHECKPOINT_HEADER_SIZE);
//         out.close();
//         std::cerr << "[RunOneCheckpointRun] wrote header, " << CHECKPOINT_HEADER_SIZE << " bytes\n";
//     }

//     char hex[17];
//     std::snprintf(hex, sizeof(hex), "%016" PRIx64, run_start_seq);
//     std::string path = trlmap_dir_ + "/" + std::string(hex) + ".chk";
//     ReleaseAllWriterSlots();

//     // Per batch of k chunks: acquire, close L0, checkpoint k chunks and append to .chk, open new L0, release.
//     while (nextChunkIdx < numChunks_ && !checkpoint_stop_.load(std::memory_order_relaxed)) {
//         uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(numChunks_ - nextChunkIdx, checkpoint_max_chunks_per_batch_));
//         AcquireAllWriterSlots();
//         FlushAndCloseCurrentL0LogFile(run_start_seq);  // close L0; if current log would be deleted by retention, migrate buffer to a safe file first
//         std::vector<uint8_t> batch = CheckpointKChunks(nextChunkIdx, k);
//         if (batch.empty()) {
//             std::cerr << "[RunOneCheckpointRun] CheckpointKChunks returned empty batch at nextChunkIdx=" << nextChunkIdx << "\n";
//             OpenNewL0LogFileAtEndOfCheckpoint();
//             ReleaseAllWriterSlots();
//             break;
//         }
//         std::ofstream out(path, std::ios::binary | std::ios::app);
//         if (!out) {
//             std::cerr << "[RunOneCheckpointRun] failed to open " << path << " for append\n";
//             OpenNewL0LogFileAtEndOfCheckpoint();
//             ReleaseAllWriterSlots();
//             break;
//         }
//         out.write(reinterpret_cast<const char*>(batch.data()), static_cast<std::streamsize>(batch.size()));
//         uint64_t afterSeq = GetPersistenceSequence();
//         out.close();
//         out.open(path, std::ios::binary | std::ios::in | std::ios::out);
//         if (out) {
//             out.seekp(static_cast<std::streamoff>(CHECKPOINT_LAST_ID_OFFSET));
//             uint8_t buf[8];
//             WriteUint64LE(buf, afterSeq);
//             out.write(reinterpret_cast<const char*>(buf), 8);
//         }
//         checkpoint_last_processed_chunk_idx_ = static_cast<int64_t>(nextChunkIdx + k - 1);
//         nextChunkIdx += k;
//         // So replay applies this log *after* the next batch (not before): otherwise the next batch would overwrite chunks and drop these entries.
//         IncrementPersistenceSequence();
//         OpenNewL0LogFileAtEndOfCheckpoint();  // open new L0 after section; seq is now same as next batch, replay applies chk first on tie
//         ReleaseAllWriterSlots();
//     }

//     if (nextChunkIdx >= numChunks_) {
//         AcquireAllWriterSlots();
//         changes_since_last_checkpoint_.store(0, std::memory_order_release);
//         std::vector<std::string> to_remove;
//         {
//             std::lock_guard<std::mutex> lock(file_list_mutex_);
//             for (const std::string& p : checkpoint_files_) {
//                 if (ParseTrlmapFileNumber(p) < run_start_seq) to_remove.push_back(p);
//             }
//             for (const std::string& p : l0_log_files_) {
//                 if (ParseTrlmapFileNumber(p) < run_start_seq) to_remove.push_back(p);
//             }
//             for (const std::string& p : compaction_log_files_) {
//                 if (ParseTrlmapFileNumber(p) < run_start_seq) to_remove.push_back(p);
//             }
//         }
//         if (!to_remove.empty()) {
//             std::cerr << "[Checkpoint] mass deletion: run_start_seq=" << run_start_seq
//                       << ", removing " << to_remove.size() << " file(s)\n";
//             for (const std::string& p : to_remove)
//                 std::cerr << "[Checkpoint]   remove: " << p << "\n";
//         }
//         std::error_code ec;
//         for (const std::string& p : to_remove) {
//             std::filesystem::remove(p, ec);
//             RemoveFile(p);
//         }
//         checkpoint_last_processed_chunk_idx_ = -1;
//         checkpoint_run_start_seq_ = 0;
//         OpenNewL0LogFileAtEndOfCheckpoint();
//         ReleaseAllWriterSlots();
//     }
// }

bool TRLMap::WriteOneCheckpointBatch() {
    uint64_t nextStart = checkpoint_next_chunk_idx_;
    if (nextStart >= numChunks_)
        return false;

    uint64_t current_chk_seq = (nextStart > 0) ? checkpoint_run_start_seq_ : 0;

    // Flush and close current L0 log so next L0 writes open a new file.
    WriteL0LogBuffer(false);
    if (current_l0_log_fd_ >= 0) {
        close(current_l0_log_fd_);
        current_l0_log_fd_ = -1;
        current_l0_log_path_.clear();
    }
    IncrementPersistenceSequence();

    if (nextStart == 0) {
        uint64_t run_start_seq = (checkpoint_run_start_seq_ == 0)
            ? GetPersistenceSequence()
            : checkpoint_run_start_seq_;
        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016" PRIx64, run_start_seq);
        std::string path = trlmap_dir_ + "/" + std::string(hex) + ".chk";
        if (!trlmap_dir_.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(trlmap_dir_, ec);
            std::ofstream out(path, std::ios::binary);
            if (out) {
                current_chk_seq = run_start_seq;
                checkpoint_run_start_seq_ = run_start_seq;
                uint8_t header[CHECKPOINT_HEADER_SIZE];
                WriteUint16LE(header + 0, CHECKPOINT_VERSION);
                WriteUint64LE(header + 2, run_start_seq);
                WriteUint64LE(header + 10, run_start_seq);
                header[18] = static_cast<uint8_t>(bitSpacePower_);
                header[19] = lookaheadBits_;
                header[20] = valueBits_;
                out.write(reinterpret_cast<const char*>(header), CHECKPOINT_HEADER_SIZE);
                out.close();
                AddCheckpointFile(path);
                std::cerr << "[Chk] created " << path << " run_start_seq=" << run_start_seq << "\n";
            } else {
                std::cerr << "[Chk] failed to create .chk file: " << path << "\n";
                return false;
            }
        }
    }

    uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(
        numChunks_ - nextStart, checkpoint_max_chunks_per_batch_));
    std::cerr << "[LOCK] WriteOneCheckpointBatch acquiring chunks " << nextStart << ".." << (nextStart + k - 1) << "\n";
    for (uint32_t i = 0; i < k; i++) {
        LockChunk(nextStart + i);
    }
    size_t total = 9;
    for (uint32_t i = 0; i < k; i++) {
        total += GetSerializedChunkSizeLocked(nextStart + i);
    }
    std::vector<uint8_t> batch(total);
    uint8_t* p = batch.data();
    WriteUint64LE(p, GetPersistenceSequence());
    p[8] = static_cast<uint8_t>(k - 1);
    size_t offset = 9;
    for (uint32_t i = 0; i < k; i++) {
        size_t n = SerializeChunkLocked(nextStart + i, p + offset, total - offset);
        offset += n;
    }
    for (uint32_t i = 0; i < k; i++) {
        UnlockChunk(nextStart + i);
    }
    checkpoint_next_chunk_idx_ = nextStart + k;

    char path_hex[17];
    std::snprintf(path_hex, sizeof(path_hex), "%016" PRIx64, current_chk_seq);
    std::string chk_path = trlmap_dir_ + "/" + std::string(path_hex) + ".chk";
    int fd = open(chk_path.c_str(), O_WRONLY | O_APPEND | O_SYNC);
    if (fd < 0) {
        std::cerr << "[Chk] open append failed: path=" << chk_path << " errno=" << errno << "\n";
        return false;
    }
    ssize_t nw = write(fd, batch.data(), total);
    close(fd);
    if (nw != static_cast<ssize_t>(total)) {
        std::cerr << "[Chk] short write: path=" << chk_path << " wrote=" << nw << " expected=" << total << "\n";
        return false;
    }
    std::cerr << "[Chk] appended batch " << total << " bytes to " << chk_path << " (chunks " << nextStart << ".." << (nextStart + k - 1) << ")\n";
    IncrementPersistenceSequence();
    return true;
}

void TRLMap::RunOneCheckpointRun() {
    uint64_t nextCheckpointingStart = checkpoint_next_chunk_idx_;

    std::cerr << "[Chk] RunOneCheckpointRun start: nextStart=" << nextCheckpointingStart << " numChunks=" << numChunks_ << "\n";

    uint64_t current_chk_seq = 0;  // seq of .chk we're writing to this run; set when we create or from resume state
    if (nextCheckpointingStart > 0)
        current_chk_seq = checkpoint_run_start_seq_;
    while (nextCheckpointingStart < numChunks_) {
        std::cerr << "[LOCK] RunOneCheckpointRun iteration acquiring all writer slots\n";
        AcquireAllWriterSlots();

        // Flush and close current L0 log so next L0 writes will open a new file (we hold all slots here).
        {
            // std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
            // if (current_l0_log_fd_ >= 0) {
            //     int write_fd = current_l0_log_fd_;
            //     std::vector<uint8_t> to_write;
            //     to_write.swap(l0_log_buffer_);
            //     if (!to_write.empty()) {
            //         const uint8_t* p = to_write.data();
            //         size_t remaining = to_write.size();
            //         while (remaining > 0) {
            //             ssize_t n = write(write_fd, p, remaining);
            //             if (n <= 0) {
            //                 std::cerr << "[Chk] L0 flush write failed: errno=" << errno << "\n";
            //                 break;
            //             }
            //             p += static_cast<size_t>(n);
            //             remaining -= static_cast<size_t>(n);
            //         }
            //     }
                WriteL0LogBuffer(false);
                internal_l0_entry_count_.store(0, std::memory_order_relaxed);
                close(current_l0_log_fd_);
                current_l0_log_fd_ = -1;
                current_l0_log_path_.clear();
        }

        IncrementPersistenceSequence();

        if (nextCheckpointingStart == 0) {
            uint64_t run_start_seq = (checkpoint_run_start_seq_ == 0)
                ? GetPersistenceSequence()
                : checkpoint_run_start_seq_;
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016" PRIx64, run_start_seq);
            std::string path = trlmap_dir_ + "/" + std::string(hex) + ".chk";
            if (!trlmap_dir_.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(trlmap_dir_, ec);
                std::ofstream out(path, std::ios::binary);
                if (out) {
                    current_chk_seq = run_start_seq;
                    uint8_t header[CHECKPOINT_HEADER_SIZE];
                    WriteUint16LE(header + 0, CHECKPOINT_VERSION);
                    WriteUint64LE(header + 2, run_start_seq);
                    WriteUint64LE(header + 10, run_start_seq);
                    header[18] = static_cast<uint8_t>(bitSpacePower_);
                    header[19] = lookaheadBits_;
                    header[20] = valueBits_;
                    out.write(reinterpret_cast<const char*>(header), CHECKPOINT_HEADER_SIZE);
                    out.close();
                    AddCheckpointFile(path);
                    std::cerr << "[Chk] created " << path << " run_start_seq=" << run_start_seq << "\n";
                } else {
                    std::cerr << "[Chk] failed to create .chk file: " << path << "\n";
                }
            }
        }

        uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(
            numChunks_ - nextCheckpointingStart, checkpoint_max_chunks_per_batch_));
        std::cerr << "[LOCK] RunOneCheckpointRun acquiring chunks " << nextCheckpointingStart << ".." << (nextCheckpointingStart + k - 1) << "\n";
        for (uint32_t i = 0; i < k; i++) {
            LockChunk(nextCheckpointingStart + i);
        }

        size_t total = 9;
        for (uint32_t i = 0; i < k; i++) {
            total += GetSerializedChunkSizeLocked(nextCheckpointingStart + i);
        }
        std::vector<uint8_t> batch(total);
        uint8_t* p = batch.data();
        WriteUint64LE(p, GetPersistenceSequence());
        p[8] = static_cast<uint8_t>(k - 1);
        size_t offset = 9;
        for (uint32_t i = 0; i < k; i++) {
            size_t n = SerializeChunkLocked(nextCheckpointingStart + i, p + offset, total - offset);
            offset += n;
        }

        // Unlock chunks so they can be reused by the next batch.
        for (uint32_t i = 0; i < k; i++) {
            UnlockChunk(nextCheckpointingStart + i);
        }
        checkpoint_next_chunk_idx_ = nextCheckpointingStart + k;
        nextCheckpointingStart = checkpoint_next_chunk_idx_;
        //////////

        char path_hex[17];
        std::snprintf(path_hex, sizeof(path_hex), "%016" PRIx64, current_chk_seq);
        std::string chk_path = trlmap_dir_ + "/" + std::string(path_hex) + ".chk";
        int fd = open(chk_path.c_str(), O_WRONLY | O_APPEND | O_SYNC);
        if (fd >= 0) {
            ssize_t nw = write(fd, batch.data(), total);
            close(fd);
            if (nw != static_cast<ssize_t>(total)) {
                std::cerr << "[Chk] short write: path=" << chk_path << " wrote=" << nw << " expected=" << total << " errno=" << errno << "\n";
            } else {
                std::cerr << "[Chk] appended batch " << total << " bytes to " << chk_path << " (chunks " << (nextCheckpointingStart - k) << ".." << (nextCheckpointingStart - 1) << ")\n";
            }
        } else {
            std::cerr << "[Chk] open append failed: path=" << chk_path << " errno=" << errno << " (" << std::strerror(errno) << ")\n";
        }

        IncrementPersistenceSequence();
        ReleaseAllWriterSlots();
    }

    // Run completed: remove older .chk / .log / .cmp files (seq < completed run's seq).
    // Scan directory so we remove by numeric seq regardless of in-memory list state.
    // Unlink all, then fsync the directory once so the batch of deletes is persistent.
    if (current_chk_seq > 0 && !trlmap_dir_.empty()) {
        std::vector<std::string> to_remove;
        std::error_code ec;
        if (std::filesystem::is_directory(trlmap_dir_, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(trlmap_dir_, ec)) {
                if (ec || !entry.is_regular_file(ec)) continue;
                std::string path = entry.path().string();
                std::string ext = entry.path().extension().string();
                if ((ext == ".log" || ext == ".cmp" || ext == ".chk") && ParseTrlmapFileNumber(path) < current_chk_seq)
                    to_remove.push_back(path);
            }
        }
        for (const std::string& p : to_remove) {
            std::filesystem::remove(p, ec);
            RemoveFile(p);
        }
        if (!to_remove.empty()) {
            int dir_fd = open(trlmap_dir_.c_str(), O_RDONLY);
            if (dir_fd >= 0) {
                if (fsync(dir_fd) != 0) {
                    std::cerr << "[Chk] retention: fsync(dir) failed errno=" << errno << " (" << std::strerror(errno) << ")\n";
                }
                close(dir_fd);
            }
        }
    }

    std::cerr << "[Chk] RunOneCheckpointRun done\n";
    checkpoint_next_chunk_idx_ = 0;
}

size_t TRLMap::GetSerializedChunkSizeLocked(uint64_t chunkIdx) const {
    if (chunkIdx >= numChunks_) return 0;
    uint32_t ec = chunks_[chunkIdx].elementCount;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry_);
    return TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + entryBytes;
}

size_t TRLMap::SerializeChunkLocked(uint64_t chunkIdx, uint8_t* out, size_t outCapacity) {
    if (chunkIdx >= numChunks_ || out == nullptr || outCapacity == 0) return 0;
    const Chunk& chunk = chunks_[chunkIdx];
    uint32_t ec = chunk.elementCount;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry_);
    size_t totalSize = TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + entryBytes;
    if (outCapacity < totalSize) return 0;
    WriteUint64LE(out, chunkIdx);
    out[8] = static_cast<uint8_t>(bitsPerEntry_);
    WriteUint32LE(out + 9, ec);
    size_t bitmapOffset = chunkIdx * TRLMAP_CHUNK_BITMAP_BYTES;
    if (bitmap_ != nullptr && bitmapOffset + TRLMAP_CHUNK_BITMAP_BYTES <= bitmapSize_) {
        std::memcpy(out + TRLMAP_CHUNK_HEADER_SIZE, bitmap_ + bitmapOffset, TRLMAP_CHUNK_BITMAP_BYTES);
    } else {
        std::memset(out + TRLMAP_CHUNK_HEADER_SIZE, 0, TRLMAP_CHUNK_BITMAP_BYTES);
    }
    if (entryBytes > 0 && chunk.entries != nullptr) {
        std::memcpy(out + TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES, chunk.entries, entryBytes);
    }
    return totalSize;
}

std::vector<uint8_t> TRLMap::CheckpointKChunks(uint64_t startChunkIdx, uint32_t k) {
    std::vector<uint8_t> out;
    if (k == 0 || startChunkIdx + k > numChunks_) return out;
    if (k > 256) k = 256;
    std::cerr << "[LOCK] CheckpointKChunks acquiring chunks " << startChunkIdx << ".." << (startChunkIdx + k - 1) << "\n";
    for (uint32_t i = 0; i < k; i++) {
        LockChunk(startChunkIdx + i);
    }
    IncrementPersistenceSequence();
    uint64_t seq = GetPersistenceSequence();
    size_t total = 9;
    for (uint32_t i = 0; i < k; i++) {
        total += GetSerializedChunkSizeLocked(startChunkIdx + i);
    }
    out.resize(total);
    uint8_t* p = out.data();
    WriteUint64LE(p, seq);
    p[8] = static_cast<uint8_t>(k - 1);  // 0 = 1 chunk, 255 = 256 chunks
    size_t offset = 9;
    for (uint32_t i = 0; i < k; i++) {
        size_t n = SerializeChunkLocked(startChunkIdx + i, p + offset, total - offset);
        offset += n;
    }
    IncrementPersistenceSequence();
    for (uint32_t i = 0; i < k; i++) {
        UnlockChunk(startChunkIdx + i);
    }
    return out;
}

// Helper function to unpack bits from a byte array at a specific bit offset
static inline uint64_t UnpackBits(const uint8_t* data, size_t bitOffset, uint32_t numBits) {
    size_t byteIdx = bitOffset / 8;
    size_t bitIdx = bitOffset % 8;
    uint64_t result = 0;
    
    for (uint32_t i = 0; i < numBits; i++) {
        uint64_t bit = (data[byteIdx] >> bitIdx) & 1;
        result |= (bit << i);
        bitIdx++;
        if (bitIdx >= 8) {
            bitIdx = 0;
            byteIdx++;
        }
    }
    
    return result;
}

// --- Replay: merge checkpoint + log streams by sequence number ---

namespace {

constexpr uint64_t kReplayExhaustedSeq = UINT64_MAX;

struct CheckpointStream {
    std::string path;
    std::ifstream f;
    uint64_t current_seq = kReplayExhaustedSeq;
    std::vector<uint8_t> current_batch;
    uint32_t current_k = 0;
    bool exhausted = true;

    bool Open(const std::string& p) {
        path = p;
        std::cerr << "[CheckpointStream::Open] path=" << path << "\n";
        f.open(path, std::ios::binary);
        if (!f) {
            std::cerr << "[CheckpointStream::Open] failed to open file\n";
            return false;
        }
        uint8_t header[CHECKPOINT_HEADER_SIZE];
        f.read(reinterpret_cast<char*>(header), CHECKPOINT_HEADER_SIZE);
        std::streamsize gcount = f.gcount();
        if (gcount != static_cast<std::streamsize>(CHECKPOINT_HEADER_SIZE)) {
            std::cerr << "[CheckpointStream::Open] header read short: gcount=" << gcount << " expected=" << CHECKPOINT_HEADER_SIZE << "\n";
            return false;
        }
        if (ReadUint16LE(header) != CHECKPOINT_VERSION) {
            std::cerr << "[CheckpointStream::Open] version mismatch: got " << ReadUint16LE(header) << " expected " << CHECKPOINT_VERSION << "\n";
            return false;
        }
        exhausted = false;
        bool ok = LoadNext();
        if (!ok) {
            exhausted = true;
            current_seq = kReplayExhaustedSeq;
        }
        std::cerr << "[CheckpointStream::Open] LoadNext()=" << (ok ? "true" : "false") << " current_seq=" << current_seq << " current_k=" << current_k << "\n";
        return true;  // opened (bootstrap with no batches is valid; stream is just exhausted)
    }
    bool LoadNext() {
        if (exhausted) return false;
        uint8_t prefix[CHECKPOINT_BATCH_PREFIX_SIZE];
        f.read(reinterpret_cast<char*>(prefix), CHECKPOINT_BATCH_PREFIX_SIZE);
        std::streamsize gcount = f.gcount();
        if (gcount != static_cast<std::streamsize>(CHECKPOINT_BATCH_PREFIX_SIZE)) {
            std::cerr << "[CheckpointStream::LoadNext] prefix read short: gcount=" << gcount << " expected=" << CHECKPOINT_BATCH_PREFIX_SIZE << "\n";
            exhausted = true;
            current_seq = kReplayExhaustedSeq;
            return false;
        }
        current_seq = ReadUint64LE(prefix);
        current_k = static_cast<uint32_t>(prefix[8]) + 1;
        current_batch.clear();
        for (uint32_t i = 0; i < current_k; i++) {
            uint8_t chunkHeader[TRLMAP_CHUNK_HEADER_SIZE];
            if (!f.read(reinterpret_cast<char*>(chunkHeader), TRLMAP_CHUNK_HEADER_SIZE) ||
                f.gcount() != static_cast<std::streamsize>(TRLMAP_CHUNK_HEADER_SIZE)) {
                std::cerr << "[CheckpointStream::LoadNext] chunk " << i << " header read failed gcount=" << f.gcount() << "\n";
                exhausted = true;
                current_seq = kReplayExhaustedSeq;
                return false;
            }
            uint32_t bitsPerEntry = chunkHeader[8];
            uint32_t elementCount = ReadUint32LE(chunkHeader + 9);
            size_t payloadBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
            size_t chunkSize = TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + payloadBytes;
            size_t prev = current_batch.size();
            current_batch.resize(prev + chunkSize);
            std::memcpy(current_batch.data() + prev, chunkHeader, TRLMAP_CHUNK_HEADER_SIZE);
            size_t bodyBytes = chunkSize - TRLMAP_CHUNK_HEADER_SIZE;
            if (!f.read(reinterpret_cast<char*>(current_batch.data() + prev + TRLMAP_CHUNK_HEADER_SIZE), static_cast<std::streamsize>(bodyBytes)) ||
                f.gcount() != static_cast<std::streamsize>(bodyBytes)) {
                std::cerr << "[CheckpointStream::LoadNext] chunk " << i << " body read failed: need " << bodyBytes << " gcount=" << f.gcount() << "\n";
                exhausted = true;
                current_seq = kReplayExhaustedSeq;
                return false;
            }
        }
        return true;
    }
};

struct LogStream {
    std::string path;
    std::ifstream f;
    uint64_t current_seq = kReplayExhaustedSeq;
    std::vector<uint8_t> current_block;
    bool is_l0 = true;
    bool exhausted = true;

    bool Open(const std::string& p, bool l0) {
        path = p;
        is_l0 = l0;
        f.open(path, std::ios::binary);
        if (!f) return false;
        if (is_l0) {
            current_seq = ParseTrlmapFileNumber(path);
            current_block.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        } else {
            uint8_t seq_buf[8];
            if (!f.read(reinterpret_cast<char*>(seq_buf), 8) || f.gcount() != 8) {
                exhausted = true;
                return false;
            }
            current_seq = ReadUint64LE(seq_buf);
            current_block.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
        exhausted = true;
        return true;
    }
};

static bool ApplyCheckpointBatch(TRLMap* map, const uint8_t* data, size_t dataLen, uint32_t k,
                                 uint64_t batch_seq, std::vector<uint64_t>* max_chk_seq_per_chunk) {
    size_t offset = 0;
    for (uint32_t i = 0; i < k && offset + TRLMAP_CHUNK_HEADER_SIZE <= dataLen; i++) {
        uint64_t chunkIdx = ReadUint64LE(data + offset);
        uint32_t bitsPerEntry = data[offset + 8];
        uint32_t elementCount = ReadUint32LE(data + offset + 9);
        size_t payloadBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
        size_t chunkSize = TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + payloadBytes;
        if (offset + chunkSize > dataLen) {
            std::cerr << "[ApplyCheckpointBatch] chunk " << i << " overrun: offset=" << offset << " chunkSize=" << chunkSize << " dataLen=" << dataLen << "\n";
            return false;
        }
        if (!map->DeserializeChunk(chunkIdx, data + offset, chunkSize)) {
            std::cerr << "[ApplyCheckpointBatch] DeserializeChunk failed: chunkIdx=" << chunkIdx << " bitsPerEntry=" << (unsigned)bitsPerEntry << " elementCount=" << elementCount << " chunkSize=" << chunkSize << "\n";
            return false;
        }
        if (max_chk_seq_per_chunk && chunkIdx < max_chk_seq_per_chunk->size()) {
            if ((*max_chk_seq_per_chunk)[chunkIdx] < batch_seq)
                (*max_chk_seq_per_chunk)[chunkIdx] = batch_seq;
        }
        offset += chunkSize;
    }
    return true;
}

static bool ApplyL0Block(TRLMap* map, const uint8_t* data, size_t dataLen, uint8_t valueBits,
                        uint64_t log_block_seq, const std::vector<uint64_t>& max_chk_seq_per_chunk) {
    uint32_t vb = valueBits;
    if (vb == 0) vb = 1;
    if (vb > 64) vb = 64;
    size_t offset_byte = 0;
    while (offset_byte < dataLen) {
        if (offset_byte + 1 > dataLen) break;
        uint32_t num_bits = static_cast<uint32_t>(data[offset_byte]) + 1;
        if (num_bits > 64) num_bits = 64;
        size_t entry_bits = 8 + num_bits + vb;
        size_t entry_bytes = (entry_bits + 7) / 8;
        if (offset_byte + entry_bytes > dataLen) break;
        size_t bit_start = offset_byte * 8;
        uint64_t hash = UnpackBits(data, bit_start + 8, num_bits);
        // Log stores top num_bits of hash; place them in high bits so InsertFromHash's slot/lookahead derivation works
        if (num_bits < 64) hash <<= (64 - num_bits);
        uint64_t value = UnpackBits(data, bit_start + 8 + num_bits, vb);
        map->ReplayL0EntryIfAfterCheckpoint(hash, static_cast<uint16_t>(value & ((1ULL << vb) - 1)),
                                            log_block_seq, max_chk_seq_per_chunk);
        offset_byte += entry_bytes;
    }
    return true;
}

}  // namespace

bool TRLMap::Replay() {
    // Re-scan directory so we use a current snapshot; another process may have run retention
    // and deleted files after our LoadFileList(), which would make the in-memory list stale.
    std::vector<std::string> chk_paths, log_paths, cmp_paths;
    if (!trlmap_dir_.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(trlmap_dir_, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(trlmap_dir_, ec)) {
                if (ec || !entry.is_regular_file(ec)) continue;
                std::string path = entry.path().string();
                std::string ext = entry.path().extension().string();
                if (ext == ".log") log_paths.push_back(path);
                else if (ext == ".cmp") cmp_paths.push_back(path);
                else if (ext == ".chk") chk_paths.push_back(path);
            }
            std::sort(chk_paths.begin(), chk_paths.end(), PathLessByNumber);
            std::sort(log_paths.begin(), log_paths.end(), PathLessByNumber);
            std::sort(cmp_paths.begin(), cmp_paths.end(), PathLessByNumber);
        }
    }
    std::cerr << "[Replay] === files at start of replay ===\n";
    std::cerr << "[Replay] checkpoint (.chk): " << chk_paths.size() << " file(s)\n";
    for (size_t i = 0; i < chk_paths.size(); i++) {
        std::cerr << "[Replay]   .chk[" << i << "] " << chk_paths[i] << "\n";
    }
    std::cerr << "[Replay] L0 log (.log): " << log_paths.size() << " file(s)\n";
    for (size_t i = 0; i < log_paths.size(); i++) {
        std::cerr << "[Replay]   .log[" << i << "] " << log_paths[i] << "\n";
    }
    std::cerr << "[Replay] compaction (.cmp): " << cmp_paths.size() << " file(s)\n";
    for (size_t i = 0; i < cmp_paths.size(); i++) {
        std::cerr << "[Replay]   .cmp[" << i << "] " << cmp_paths[i] << "\n";
    }
    std::cerr << "[Replay] ---\n";
    std::vector<CheckpointStream> chk_streams;
    chk_streams.reserve(2);
    for (size_t i = 0; i < chk_paths.size() && i < 2; i++) {
        CheckpointStream s;
        if (s.Open(chk_paths[i])) {
            chk_streams.push_back(std::move(s));
        } else {
            std::cerr << "[Replay] CheckpointStream::Open failed for " << chk_paths[i] << "\n";
        }
    }
    std::cerr << "[Replay] opened " << chk_streams.size() << " checkpoint streams\n";
    std::vector<uint64_t> max_chk_seq_per_chunk(numChunks_, 0);
    std::vector<LogStream> log_streams;
    for (const std::string& p : log_paths) {
        LogStream s;
        if (s.Open(p, true))
            log_streams.push_back(std::move(s));
    }
    for (const std::string& p : cmp_paths) {
        LogStream s;
        if (s.Open(p, false))
            log_streams.push_back(std::move(s));
    }

    uint64_t last_seq = 0;
    while (true) {
        uint64_t min_seq = kReplayExhaustedSeq;
        int which = -1;
        bool is_chk = false;
        for (size_t i = 0; i < chk_streams.size(); i++) {
            if (chk_streams[i].current_seq < min_seq) {
                min_seq = chk_streams[i].current_seq;
                which = static_cast<int>(i);
                is_chk = true;
            }
        }
        for (size_t i = 0; i < log_streams.size(); i++) {
            if (log_streams[i].current_seq < min_seq) {
                min_seq = log_streams[i].current_seq;
                which = static_cast<int>(i);
                is_chk = false;
            }
        }
        if (which < 0) break;

        if (is_chk) {
            CheckpointStream& s = chk_streams[static_cast<size_t>(which)];
            if (!ApplyCheckpointBatch(this, s.current_batch.data(), s.current_batch.size(), s.current_k,
                                      min_seq, &max_chk_seq_per_chunk)) {
                std::cerr << "[Replay] ApplyCheckpointBatch returned false\n";
                return false;
            }
            std::cerr << "[Replay] chk seq=" << min_seq << " k=" << s.current_k << "\n";
            s.LoadNext();
        } else {
            LogStream& s = log_streams[static_cast<size_t>(which)];
            if (s.is_l0 && !ApplyL0Block(this, s.current_block.data(), s.current_block.size(), valueBits_,
                                         min_seq, max_chk_seq_per_chunk)) {
                std::cerr << "[Replay] ApplyL0Block returned false\n";
                return false;
            }
            std::cerr << "[Replay] log seq=" << min_seq << " is_l0=" << s.is_l0 << " block_size=" << s.current_block.size() << "\n";
            s.current_seq = kReplayExhaustedSeq;
        }
        if (min_seq > last_seq) last_seq = min_seq;
    }

    std::cerr << "[Replay] merge done, last_seq=" << last_seq << "\n";
    SetPersistenceSequence(last_seq);
    if (checkpoint_worker_enabled_.load(std::memory_order_relaxed))
        StartCheckpointWorker();  // start worker after replay so it runs for subsequent writes
    return true;
}

std::vector<uint16_t> TRLMap::Get(const uint8_t* key, size_t keyLen) {
    std::vector<uint16_t> result;
    
    // Hash only the key (same as Put)
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    // Extract lookahead using configurable lookaheadBits_
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (lookaheadBits_ - lookaheadConsumed_))) % (1ULL << (lookaheadBits_ - lookaheadConsumed_)));
    uint64_t bitOffset = slot % 1024;
    
    uint64_t chunkIdx = slot >> 10;
    
    std::cerr << "[LOCK] Get acquiring chunk " << chunkIdx << "\n";
    LockChunk(chunkIdx);
    
    // Check if bitmap bit is set - if not, return empty result
    bool bitmapSet = (bitmap_[slot / 8] & (1 << (slot % 8))) != 0;
    
    if (bitmapSet) {
        // Get target array
        uint8_t* targetArray = chunks_[chunkIdx].entries;
        uint32_t elementCount = chunks_[chunkIdx].elementCount;
        uint32_t bitsPerEntry = 2 + lookaheadBits_ + valueBits_;  // continuation + lookahead + value + consumed bit
            
            if (targetArray != nullptr && elementCount > 0) {
                // DEBUG: Print raw entry data
                // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " Raw entry data (first " << std::min(static_cast<size_t>(elementCount * bitsPerEntry / 8 + 1), static_cast<size_t>(32)) << " bytes): ";
                // for (size_t dbg = 0; dbg < std::min(static_cast<size_t>(elementCount * bitsPerEntry / 8 + 1), static_cast<size_t>(32)); dbg++) {
                //     std::cerr << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(targetArray[dbg]) << " ";
                // }
                // std::cerr << std::dec << std::endl;
                
                // Count bits set to 1 in global bitmap for this chunk up to (but not including) bit offset
                // This tells us how many slots come BEFORE our target slot
                uint64_t chunkStartSlot = chunkIdx * 1024;
                uint64_t startByte = chunkStartSlot / 8;
                uint64_t endSlot = chunkStartSlot + bitOffset;
                uint64_t endByte = endSlot / 8;
                uint64_t endBitPos = endSlot % 8;
                
                int slotCount = 0;
                // Count full bytes
                for (uint64_t i = startByte; i < endByte; i++) {
                    slotCount += PopCount8(bitmap_[i]);
                }
                // Count bits in the last byte up to (but not including) endBitPos
                // In Put: mask is (0xFF >> (7 - endBitPos)) which includes bits 0 through endBitPos (inclusive)
                //        But since bitmap bit is set AFTER counting, bit at endBitPos is 0, so we effectively count bits 0 through (endBitPos-1)
                // In Get: bitmap bit is already set, so we need to explicitly exclude it by counting only bits 0 through (endBitPos-1)
                uint8_t lastByte = bitmap_[endByte];
                uint8_t lastByteStripped;
                if (endBitPos == 0) {
                    // If endBitPos is 0, we're at the start of the byte, so count nothing from this byte
                    lastByteStripped = 0;
                } else {
                    // Mask to include bits 0 through (endBitPos-1) only
                    // For endBitPos=5: we want bits 0-4, which is (0xFF >> (8-5)) = (0xFF >> 3) = 0x1F = 00011111
                    // This matches Put's effective behavior (counting bits 0-4 when endBitPos=5 and bit 5 is 0)
                    lastByteStripped = lastByte & (0xFF >> (8 - endBitPos));
                }
                slotCount += PopCount8(lastByteStripped);
                
                // Also need to check if the current slot's bitmap bit is set and exclude it
                // The current slot is at bitOffset within the chunk, which maps to a bit in the bitmap
                uint64_t currentSlotBitInChunk = bitOffset;
                uint64_t currentSlotByteInChunk = currentSlotBitInChunk / 8;
                uint64_t currentSlotBitInByte = currentSlotBitInChunk % 8;
                uint64_t currentSlotByteIdx = chunkStartSlot / 8 + currentSlotByteInChunk;
                if (currentSlotByteIdx == endByte && currentSlotBitInByte == endBitPos) {
                    // The current slot's bit is in the last byte we're counting
                    // We've already excluded it with the mask, but let's verify by checking if it's set
                    if ((bitmap_[currentSlotByteIdx] & (1 << currentSlotBitInByte)) != 0) {
                        // It's set, and we've already excluded it with the mask, so we're good
                    }
                } else if (currentSlotByteIdx < endByte) {
                    // The current slot's bit is in a byte we fully counted - we need to subtract 1
                    // because we counted it but shouldn't have
                    if ((bitmap_[currentSlotByteIdx] & (1 << currentSlotBitInByte)) != 0) {
                        slotCount--;
                    }
                }
                
                // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " slotCount=" << slotCount 
                //           << " elementCount=" << elementCount << " bitsPerEntry=" << bitsPerEntry << std::endl;
                
                // Find entries for this slot using optimized mask-based scanning
                uint32_t slotsCovered = 0;
                
                // Fast scan using 64-bit mask operations
                size_t totalBits = static_cast<size_t>(elementCount) * bitsPerEntry;
                size_t numUint64Chunks = (totalBits + 63) / 64;
                size_t maskVectorSize = continuationBitMask_.size();
                
                uint32_t fastScanEntryIdx = 0;
                
                // Fast scan: process 64-bit chunks until we've covered >= slotCount slots
                for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
                    // Load 64 bits from entry data (may be unaligned)
                    uint64_t dataWord = 0;
                    size_t byteOffset = (fastChunkIdx * 64) / 8;
                    
                    // Read up to 8 bytes, but don't go past the end of the array
                    size_t arraySizeBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
                    size_t bytesToRead = 8;
                    if (byteOffset + bytesToRead > arraySizeBytes) {
                        bytesToRead = arraySizeBytes - byteOffset;
                    }
                    
                    for (size_t j = 0; j < bytesToRead && (byteOffset + j) < arraySizeBytes; j++) {
                        dataWord |= (static_cast<uint64_t>(targetArray[byteOffset + j]) << (j * 8));
                    }
                    
                    // Get the corresponding mask (cycle through mask vector based on chunk position)
                    size_t maskIdx = fastChunkIdx % maskVectorSize;
                    uint64_t mask = continuationBitMask_[maskIdx];
                    
                    // Count slot boundaries (continuation bit = 1) in this chunk
                    uint64_t slotBoundaries = dataWord & mask;
                    uint32_t slotsInChunk = __builtin_popcountll(slotBoundaries);
                    
                    slotsCovered += slotsInChunk;
                    
                    // Update fastScanEntryIdx: each chunk covers 64 bits = 64/bitsPerEntry entries
                    fastScanEntryIdx = static_cast<uint32_t>((fastChunkIdx + 1) * 64 / bitsPerEntry);
                    if (fastScanEntryIdx > elementCount) {
                        fastScanEntryIdx = elementCount;
                    }
                }
                
                // Backtrack: start from the last chunk we processed
                uint32_t startBacktrack = 0;
                if (fastScanEntryIdx > (64 / bitsPerEntry)) {
                    startBacktrack = fastScanEntryIdx - static_cast<uint32_t>(64 / bitsPerEntry);
                }
                if (startBacktrack > elementCount) {
                    startBacktrack = elementCount;
                }
                
                // Recalculate slotsCovered up to startBacktrack
                slotsCovered = 0;
                for (uint32_t i = 0; i < startBacktrack; i++) {
                    size_t entryBitOffset = i * bitsPerEntry;
                    size_t byteIdx = entryBitOffset / 8;
                    size_t bitIdx = entryBitOffset % 8;
                    uint8_t entryContinuation = (targetArray[byteIdx] >> bitIdx) & 1;
                    
                    if (entryContinuation == 1) {
                        slotsCovered++;
                    }
                }
                
                // Now scan one-by-one from startBacktrack to find exact position
                // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " Starting fine-grained scan from entry " << startBacktrack << std::endl;
                
                // Special case: if slotCount is 0, we're looking for slot 0 (first slot)
                // This means we should start scanning from entry 0, regardless of continuation bits
                if (slotCount == 0) {
                    uint32_t j = 0;
                    while (j < elementCount) {
                        size_t jEntryBitOffset = j * bitsPerEntry;
                        size_t jByteIdx = jEntryBitOffset / 8;
                        size_t jBitIdx = jEntryBitOffset % 8;
                        uint8_t jContinuation = (targetArray[jByteIdx] >> jBitIdx) & 1;
                        
                        // Read lookahead bits
                        size_t lookaheadBitOffset = jEntryBitOffset + 1;  // Skip continuation bit
                        uint64_t entryLookahead = UnpackBits(targetArray, lookaheadBitOffset, lookaheadBits_);
                        
                        // Check if lookahead matches
                        if (entryLookahead == lookahead) {
                            // Unpack value bits (after lookahead)
                            size_t valueBitOffset = lookaheadBitOffset + lookaheadBits_;
                            uint64_t entryValue = UnpackBits(targetArray, valueBitOffset, valueBits_);
                            // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " FOUND MATCH at entry " << j << " value=" << entryValue << std::endl;
                            result.push_back(static_cast<uint16_t>(entryValue));
                        } else {
                            // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " entry " << j << " lookahead mismatch: entryLookahead=" << entryLookahead << " expected=" << static_cast<int>(lookahead) << std::endl;
                        }
                        
                        if (jContinuation == 1) {
                            break;  // End of slot sequence (slot boundary)
                        }
                        j++;
                    }
                } else {
                    // Normal case: count slot boundaries until we reach our target slot
                    // slotCount is the number of slots BEFORE our target slot
                    // So if slotCount=1, we're looking for slot 1 (second slot)
                    // We need to see 1 slot boundary (slot 0's boundary) before we start scanning slot 1
                    // Scan through all entries, counting slot boundaries
                    for (uint32_t i = startBacktrack; i < elementCount; i++) {
                        size_t entryBitOffset = i * bitsPerEntry;
                        size_t byteIdx = entryBitOffset / 8;
                        size_t bitIdx = entryBitOffset % 8;
                        uint8_t entryContinuation = (targetArray[byteIdx] >> bitIdx) & 1;
                        
                        // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " entry " << i << " continuation=" << static_cast<int>(entryContinuation) << " slotsCovered=" << slotsCovered << " (need " << slotCount << ")" << std::endl;
                        
                        if (entryContinuation == 1) {
                            // This is a slot boundary - increment slotsCovered
                            slotsCovered++;
                            // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " entry " << i << " is slot boundary, slotsCovered=" << slotsCovered << std::endl;
                            
                            if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                                // We've seen enough slot boundaries - the NEXT entry(s) belong to our target slot
                                // Start scanning from the NEXT entry (i+1) because entry i is the boundary of the previous slot
                                uint32_t j = i + 1;
                                while (j < elementCount) {
                                    size_t jEntryBitOffset = j * bitsPerEntry;
                                    size_t jByteIdx = jEntryBitOffset / 8;
                                    size_t jBitIdx = jEntryBitOffset % 8;
                                    uint8_t jContinuation = (targetArray[jByteIdx] >> jBitIdx) & 1;
                                    
                                    // Read lookahead bits
                                    size_t lookaheadBitOffset = jEntryBitOffset + 1;  // Skip continuation bit
                                    uint64_t entryLookahead = UnpackBits(targetArray, lookaheadBitOffset, lookaheadBits_);
                                    
                                    // Check if lookahead matches
                                    if (entryLookahead == lookahead) {
                                        // Unpack value bits (after lookahead)
                                        size_t valueBitOffset = lookaheadBitOffset + lookaheadBits_;
                                        uint64_t entryValue = UnpackBits(targetArray, valueBitOffset, valueBits_);
                                        result.push_back(static_cast<uint16_t>(entryValue));
                                    }
                                    
                                    if (jContinuation == 1) {
                                        break;  // End of slot sequence (slot boundary)
                                    }
                                    j++;
                                }
                                break;  // Done scanning this slot
                            }
                        }
                        // If continuation=0, we continue to the next entry (it's part of the current slot)
                    }
                    
            }
        }
    }
    
    UnlockChunk(chunkIdx);
    return result;
}

// Helper function to shift bits right in a byte array
// Shifts numBits bits starting at srcBitOffset to dstBitOffset (dst > src)
// This is used to make room for inserting a new entry
// Optimized: uses 64-bit integer loads/stores with bitwise operations
static void ShiftBitsRight_Naive(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
    if (srcBitOffset == dstBitOffset || numBits == 0) {
        return;
    }
    
    // Work backwards (right to left) to avoid overwriting
    for (size_t i = numBits; i > 0; i--) {
        size_t srcBit = srcBitOffset + (i - 1);
        size_t dstBit = dstBitOffset + (i - 1);
        
        size_t srcByteIdx = srcBit / 8;
        size_t srcBitIdx = srcBit % 8;
        size_t dstByteIdx = dstBit / 8;
        size_t dstBitIdx = dstBit % 8;
        
        uint8_t bit = (data[srcByteIdx] >> srcBitIdx) & 1;
        if (bit) {
            data[dstByteIdx] |= (1 << dstBitIdx);
        } else {
            data[dstByteIdx] &= ~(1 << dstBitIdx);
        }
    }
}

void ShiftBitsRight(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
    if (srcBitOffset == dstBitOffset || numBits == 0) {
        return;
    }
    
    // Byte-aligned fast path: when src, dst, and numBits are all multiples of 8, use memmove.
    // This avoids bugs in the bit-shift logic when entries are byte-aligned (e.g. bitsPerEntry=16).
    if ((srcBitOffset & 7) == 0 && (dstBitOffset & 7) == 0 && (numBits & 7) == 0) {
        size_t srcByte = srcBitOffset / 8;
        size_t dstByte = dstBitOffset / 8;
        size_t numBytes = numBits / 8;
        std::memmove(data + dstByte, data + srcByte, numBytes);
        return;
    }
    
    // Calculate byte and bit positions
    size_t srcByteStart = srcBitOffset / 8;
    size_t srcBitStart = srcBitOffset % 8;
    size_t srcByteEnd = (srcBitOffset + numBits - 1) / 8;
    
    size_t dstByteStart = dstBitOffset / 8;
    size_t dstBitStart = dstBitOffset % 8;
    size_t dstByteEnd = (dstBitOffset + numBits - 1) / 8;
    
    // If total size is less than 64 bits, use byte-by-byte approach
    if (numBits < 64 && (srcByteEnd - srcByteStart + 1) < 8) {
        // Fallback to byte-by-byte for small shifts
        size_t bitsRemaining = numBits;
        size_t currentSrcBit = srcBitOffset + numBits - 1;
        size_t currentDstBit = dstBitOffset + numBits - 1;
        
        while (bitsRemaining > 0) {
            size_t srcByteIdx = currentSrcBit / 8;
            size_t srcBitInByte = currentSrcBit % 8;
            size_t dstByteIdx = currentDstBit / 8;
            size_t dstBitInByte = currentDstBit % 8;
            
            size_t srcBitsAvailable = srcBitInByte + 1;
            size_t dstBitsAvailable = dstBitInByte + 1;
            size_t chunkSize = bitsRemaining;
            if (chunkSize > srcBitsAvailable) chunkSize = srcBitsAvailable;
            if (chunkSize > dstBitsAvailable) chunkSize = dstBitsAvailable;
            
            // Extract and write bit-by-bit for small chunks
            for (size_t i = 0; i < chunkSize; i++) {
                size_t srcBit = currentSrcBit - i;
                size_t dstBit = currentDstBit - i;
                size_t srcB = srcBit / 8;
                size_t srcBIdx = srcBit % 8;
                size_t dstB = dstBit / 8;
                size_t dstBIdx = dstBit % 8;
                
                uint8_t bit = (data[srcB] >> srcBIdx) & 1;
                if (bit) {
                    data[dstB] |= (1 << dstBIdx);
                } else {
                    data[dstB] &= ~(1 << dstBIdx);
                }
            }
            
            if (currentSrcBit >= chunkSize) {
                currentSrcBit -= chunkSize;
            } else {
                break;
            }
            
            if (currentDstBit >= chunkSize) {
                currentDstBit -= chunkSize;
            } else {
                break;
            }
            
            bitsRemaining -= chunkSize;
        }
        return;
    }
    
    // Use 64-bit optimization for larger shifts
    // Work backwards (right to left) to avoid overwriting
    size_t bitsRemaining = numBits;
    size_t currentSrcByte = srcByteEnd;
    size_t currentDstByte = dstByteEnd;
    size_t currentSrcBit = (srcBitOffset + numBits - 1) % 8;
    size_t currentDstBit = (dstBitOffset + numBits - 1) % 8;
    
    while (bitsRemaining > 0) {
        // Determine how many bits we can process (up to 64)
        size_t chunkBits = bitsRemaining;
        if (chunkBits > 64) chunkBits = 64;
        
        // Calculate how many bytes we need to read for this chunk
        size_t srcBytesNeeded = ((currentSrcBit + 1 + chunkBits - 1) / 8) + 1;
        if (srcBytesNeeded > (currentSrcByte - srcByteStart + 1)) {
            srcBytesNeeded = currentSrcByte - srcByteStart + 1;
        }
        if (srcBytesNeeded > 8) srcBytesNeeded = 8;
        
        size_t dstBytesNeeded = ((currentDstBit + 1 + chunkBits - 1) / 8) + 1;
        if (dstBytesNeeded > (currentDstByte - dstByteStart + 1)) {
            dstBytesNeeded = currentDstByte - dstByteStart + 1;
        }
        if (dstBytesNeeded > 8) dstBytesNeeded = 8;
        
        // Adjust chunk size if we don't have enough bytes
        if (chunkBits > (srcBytesNeeded * 8 - (8 - currentSrcBit - 1))) {
            chunkBits = srcBytesNeeded * 8 - (8 - currentSrcBit - 1);
        }
        if (chunkBits > (dstBytesNeeded * 8 - (8 - currentDstBit - 1))) {
            chunkBits = dstBytesNeeded * 8 - (8 - currentDstBit - 1);
        }
        if (chunkBits > bitsRemaining) chunkBits = bitsRemaining;
        
        // If chunkBits is 0, we should be done (valid stopping condition)
        // But if bitsRemaining > 0, this indicates a bug
        if (chunkBits == 0) {
            if (bitsRemaining > 0) {
                // This is a bug - we have bits remaining but can't process any
                // std::cerr << "ERROR: chunkBits=0 but bitsRemaining=" << bitsRemaining 
                //           << " (srcByte=" << currentSrcByte << ", dstByte=" << currentDstByte
                //           << ", srcBit=" << currentSrcBit << ", dstBit=" << currentDstBit << ")\n";
                // assert(false && "chunkBits became 0 while bitsRemaining > 0");
            }
            break;
        }
        
        // Load source data as uint64_t (may be unaligned)
        uint64_t srcWord = 0;
        size_t srcLoadByte = currentSrcByte - srcBytesNeeded + 1;
        if (srcLoadByte < srcByteStart) srcLoadByte = srcByteStart;
        size_t dstLoadByte = currentDstByte - dstBytesNeeded + 1;
        if (dstLoadByte < dstByteStart) dstLoadByte = dstByteStart;

        // Clamp chunkBits so the chunk start stays within the loaded words (avoids underflow in
        // srcBitPosInWord/dstBitPosInWord when chunkBits exceeds the span we actually have).
        size_t srcEndBitInWord = (currentSrcByte - srcLoadByte) * 8 + currentSrcBit;
        if (chunkBits > srcEndBitInWord + 1) chunkBits = srcEndBitInWord + 1;
        size_t dstEndBitInWord = (currentDstByte - dstLoadByte) * 8 + currentDstBit;
        if (chunkBits > dstEndBitInWord + 1) chunkBits = dstEndBitInWord + 1;
        if (chunkBits == 0) break;

        // Read up to 8 bytes (may span fewer if near boundary)
        for (size_t i = 0; i < srcBytesNeeded && (srcLoadByte + i) <= currentSrcByte; i++) {
            if (srcLoadByte + i <= srcByteEnd) {
                srcWord |= (static_cast<uint64_t>(data[srcLoadByte + i]) << (i * 8));
            }
        }
        
        // Extract the relevant bits from source word
        // The bits we want start at position: (currentSrcByte - srcLoadByte) * 8 + currentSrcBit - chunkBits + 1
        size_t srcBitPosInWord = ((currentSrcByte - srcLoadByte) * 8) + currentSrcBit - chunkBits + 1;
        uint64_t srcMask = ((1ULL << chunkBits) - 1) << srcBitPosInWord;
        uint64_t extractedBits = (srcWord & srcMask) >> srcBitPosInWord;
        
        // Load destination data as uint64_t (may be unaligned)
        uint64_t dstWord = 0;
        // dstLoadByte already set above when we clamp chunkBits
        // Read up to 8 bytes
        for (size_t i = 0; i < dstBytesNeeded && (dstLoadByte + i) <= currentDstByte; i++) {
            if (dstLoadByte + i <= dstByteEnd) {
                dstWord |= (static_cast<uint64_t>(data[dstLoadByte + i]) << (i * 8));
            }
        }
        
        // Insert extracted bits into destination word
        size_t dstBitPosInWord = ((currentDstByte - dstLoadByte) * 8) + currentDstBit - chunkBits + 1;
        uint64_t dstClearMask = ~(((1ULL << chunkBits) - 1) << dstBitPosInWord);
        dstWord = (dstWord & dstClearMask) | (extractedBits << dstBitPosInWord);
        
        // Store destination word back (write only the bytes we modified)
        for (size_t i = 0; i < dstBytesNeeded && (dstLoadByte + i) <= currentDstByte; i++) {
            if (dstLoadByte + i <= dstByteEnd) {
                data[dstLoadByte + i] = static_cast<uint8_t>((dstWord >> (i * 8)) & 0xFF);
            }
        }
        
        // Move backwards
        if (chunkBits <= (currentSrcBit + 1)) {
            if (currentSrcBit >= chunkBits) {
                currentSrcBit -= chunkBits;
            } else {
                // We've reached the start of this byte, move to previous byte
                if (currentSrcByte > srcByteStart) {
                    currentSrcByte--;
                    currentSrcBit = 7;
                } else {
                    // We've reached the start boundary
                    break;
                }
            }
        } else {
            size_t bitsInCurrentByte = currentSrcBit + 1;
            size_t remainingBits = chunkBits - bitsInCurrentByte;
            if (currentSrcByte >= (remainingBits / 8) + 1) {
                currentSrcByte -= (remainingBits / 8) + 1;
                currentSrcBit = 7 - (remainingBits % 8);
            } else {
                // We've gone past the start
                break;
            }
        }
        
        if (chunkBits <= (currentDstBit + 1)) {
            if (currentDstBit >= chunkBits) {
                currentDstBit -= chunkBits;
            } else {
                // We've reached the start of this byte, move to previous byte
                if (currentDstByte > dstByteStart) {
                    currentDstByte--;
                    currentDstBit = 7;
                } else {
                    // We've reached the start boundary
                    break;
                }
            }
        } else {
            size_t bitsInCurrentByte = currentDstBit + 1;
            size_t remainingBits = chunkBits - bitsInCurrentByte;
            if (currentDstByte >= (remainingBits / 8) + 1) {
                currentDstByte -= (remainingBits / 8) + 1;
                currentDstBit = 7 - (remainingBits % 8);
            } else {
                // We've gone past the start
                break;
            }
        }
        
        bitsRemaining -= chunkBits;
        
        // Safety check: if we've gone past the start, break
        if (currentSrcByte < srcByteStart || currentDstByte < dstByteStart) {
            break;
        }
    }
}

void TRLMap::ReplayL0Entry(uint64_t hash, uint16_t value) {
    InsertFromHash(hash, value, false);
}

void TRLMap::ReplayL0EntryIfAfterCheckpoint(uint64_t hash, uint16_t value, uint64_t log_seq,
                                             const std::vector<uint64_t>& max_chk_seq_per_chunk) {
    uint64_t slot = hash >> (64 - bitSpacePower_);
    uint64_t chunkIdx = slot >> 10;
    if (chunkIdx < max_chk_seq_per_chunk.size() && max_chk_seq_per_chunk[chunkIdx] >= log_seq)
        return;  // This chunk was already checkpointed at or after this log seq; skip to avoid duplicate value
    InsertFromHash(hash, value, false);
}

void TRLMap::Put(const uint8_t* key, size_t keyLen, uint16_t value) {
    uint64_t hash = HashKey(key, keyLen);
    InsertFromHash(hash, value, true);
    // const uint64_t threshold = bitSpaceSize_ / 10;
    // if (threshold != 0 && changes_since_last_checkpoint_.load(std::memory_order_acquire) >= threshold) {
    //     checkpoint_queued_.store(true, std::memory_order_release);
    //     changes_since_last_checkpoint_.store(0, std::memory_order_release);
    // }
}

void TRLMap::InsertFromHash(uint64_t hash, uint16_t value, bool appendToLog) {
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    // Extract lookahead using configurable lookaheadBits_
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (lookaheadBits_ - lookaheadConsumed_))) % (1ULL << (lookaheadBits_ - lookaheadConsumed_)));
    uint64_t bitOffset = slot % 1024;
    
    uint64_t chunkIdx = slot >> 10;
    
    // DEBUG: Print key-value pair, slot, and lookahead
    // std::cerr << "[DEBUG Put] Inserting key (len=" << keyLen << ") value=" << value << " hash=0x" << std::hex << hash << std::dec 
    //           << " slot=" << slot << " lookahead=" << static_cast<int>(lookahead) 
    //           << " chunkIdx=" << chunkIdx << " bitOffset=" << bitOffset << std::endl;
    // std::cerr.flush();
    
    std::cerr << "[LOCK] InsertFromHash acquiring chunk " << chunkIdx << "\n";
    LockChunk(chunkIdx);

    if (appendToLog) {
        AppendL0LogEntry(hash, value);
    }
    
    // Get continuation bit before setting bitmap
    uint8_t continuationBit = static_cast<uint8_t>((bitmap_[slot / 8] >> (slot % 8)) & 1);
    bitmap_[slot / 8] |= (1 << (slot % 8));
    
    // Entry format: [continuation_bit][lookahead_bits][value_bits][lookahead_consumed_bit]
    uint8_t** targetArray = &chunks_[chunkIdx].entries;
    uint32_t* elementCount = &chunks_[chunkIdx].elementCount;
    uint32_t bitsPerEntry = 1 + lookaheadBits_ + valueBits_ + 1;  // continuation + lookahead + value + consumed bit
    
    // Get or allocate target array if null
    if (*targetArray == nullptr) {
        // Allocate initial capacity (for 4 elements, rounded up)
        uint32_t initialCapElementCount = 4;
        size_t initialAllocSize = CalculateAllocationSize(initialCapElementCount, bitsPerEntry);
        *targetArray = static_cast<uint8_t*>(std::malloc(initialAllocSize));
        if (*targetArray == nullptr) {
            UnlockChunk(chunkIdx);
            return; // Allocation failure
        }
        std::memset(*targetArray, 0, initialAllocSize);
        *elementCount = 0;
    }
    
    // Count bits set to 1 in global bitmap for this chunk up to bit offset
    // This tells us how many slots come before this slot
    uint64_t chunkStartSlot = chunkIdx * 1024;
    uint64_t startByte = chunkStartSlot / 8;
    uint64_t endSlot = chunkStartSlot + bitOffset;
    uint64_t endByte = endSlot / 8;
    uint64_t endBitPos = endSlot % 8;
    
    // Count slots BEFORE the current slot
    // We set the bitmap bit for the current slot on line 750, so we need to exclude it from the count
    int slotCount = 0;
    
    // Count full bytes before the byte containing the current slot's bit
    for (uint64_t i = startByte; i < endByte; i++) {
        slotCount += PopCount8(bitmap_[i]);
    }
    
    // Count bits in the last byte up to (but not including) endBitPos
    // This excludes the current slot's bit which is at endBitPos
    uint8_t lastByte = bitmap_[endByte];
    uint8_t lastByteStripped;
    if (endBitPos == 0) {
        // If endBitPos is 0, we're at the start of the byte, so count nothing from this byte
        // (the current slot's bit is at position 0, so we exclude the entire byte)
        lastByteStripped = 0;
    } else {
        // Mask to include bits 0 through (endBitPos-1) only, excluding bit endBitPos
        lastByteStripped = lastByte & ((1 << endBitPos) - 1);
    }
    slotCount += PopCount8(lastByteStripped);
    
    // std::cerr << "[DEBUG Put] slotCount=" << slotCount << " bitOffset=" << bitOffset << " endBitPos=" << endBitPos << " startByte=" << startByte << " endByte=" << endByte << std::endl;
    
    // Find insertion position using optimized mask-based scanning
    uint32_t insertPosition = 0;
    uint32_t slotsCovered = 0;
    uint32_t entriesForThisSlot = 0;
    
    if (*elementCount == 0) {
        // No entries, insert at position 0
        insertPosition = 0;
    } else if (slotCount == 0) {
        // Special case: slotCount == 0 means we're inserting into slot 0 (first slot)
        // Insert at position 0 (start of slot 0)
        insertPosition = 0;
        
        // Count how many entries already exist in slot 0 (to set continuation bits correctly)
        uint32_t j = 0;
        while (j < *elementCount) {
            size_t jEntryBitOffset = j * bitsPerEntry;
            size_t jByteIdx = jEntryBitOffset / 8;
            size_t jBitIdx = jEntryBitOffset % 8;
            uint8_t jContinuation = ((*targetArray)[jByteIdx] >> jBitIdx) & 1;
            entriesForThisSlot++;
            if (jContinuation == 1) {
                break;  // End of slot 0 sequence (slot boundary)
            }
            j++;
        }
    } else {
        // Fast scan using 64-bit mask operations
        size_t totalBits = static_cast<size_t>(*elementCount) * bitsPerEntry;
        size_t numUint64Chunks = (totalBits + 63) / 64;
        size_t maskVectorSize = continuationBitMask_.size();
        
        uint32_t fastScanEntryIdx = 0;
        
        // Fast scan: process 64-bit chunks until we've covered >= slotCount - 1 slots
        // for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount - 1); fastChunkIdx++) {
        for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
            // Load 64 bits from entry data (may be unaligned)
            uint64_t dataWord = 0;
            size_t byteOffset = (fastChunkIdx * 64) / 8;
            
            // Read up to 8 bytes, but don't go past the end of the array
            size_t arraySizeBytes = CalculateAllocationSize(*elementCount, bitsPerEntry);
            size_t bytesToRead = 8;
            if (byteOffset + bytesToRead > arraySizeBytes) {
                bytesToRead = arraySizeBytes - byteOffset;
            }
            
            for (size_t j = 0; j < bytesToRead && (byteOffset + j) < arraySizeBytes; j++) {
                dataWord |= (static_cast<uint64_t>((*targetArray)[byteOffset + j]) << (j * 8));
            }
            
            // Get the corresponding mask (cycle through mask vector based on chunk position)
            // The mask pattern repeats every LCM(bitsPerEntry, 64) bits = maskVectorSize * 64 bits
            size_t maskIdx = fastChunkIdx % maskVectorSize;
            uint64_t mask = continuationBitMask_[maskIdx];
            
            // Count slot boundaries (continuation bit = 1) in this chunk
            uint64_t slotBoundaries = dataWord & mask;
            uint32_t slotsInChunk = __builtin_popcountll(slotBoundaries);
            
            slotsCovered += slotsInChunk;
            
            // Update fastScanEntryIdx: each chunk covers 64 bits = 64/bitsPerEntry entries
            fastScanEntryIdx = static_cast<uint32_t>((fastChunkIdx + 1) * 64 / bitsPerEntry);
            if (fastScanEntryIdx > *elementCount) {
                fastScanEntryIdx = *elementCount;
            }
        }
        
        // Now backtrack: start from the last chunk we processed (or a bit before for safety)
        // Recalculate slotsCovered from the beginning up to the backtrack point
        uint32_t startBacktrack = 0;
        if (fastScanEntryIdx > (64 / bitsPerEntry)) {
            startBacktrack = fastScanEntryIdx - static_cast<uint32_t>(64 / bitsPerEntry);
        }
        if (startBacktrack > *elementCount) {
            startBacktrack = *elementCount;
        }
        
        // Recalculate slotsCovered up to startBacktrack
        slotsCovered = 0;
        for (uint32_t i = 0; i < startBacktrack; i++) {
            size_t entryBitOffset = i * bitsPerEntry;
            size_t byteIdx = entryBitOffset / 8;
            size_t bitIdx = entryBitOffset % 8;
            uint8_t entryContinuation = ((*targetArray)[byteIdx] >> bitIdx) & 1;
            
            if (entryContinuation == 1) {
                slotsCovered++;
            }
        }
        
        // Now scan one-by-one from startBacktrack to find exact position
        for (uint32_t i = startBacktrack; i < *elementCount; i++) {
            size_t entryBitOffset = i * bitsPerEntry;
            size_t byteIdx = entryBitOffset / 8;
            size_t bitIdx = entryBitOffset % 8;
            uint8_t entryContinuation = ((*targetArray)[byteIdx] >> bitIdx) & 1;
            
            if (entryContinuation == 1) {
                // This entry ends a slot sequence (slot boundary, non-continuation)
                slotsCovered++;
                if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                    // We've reached entries for our target slot
                    // Insert at the start of the slot (right after the boundary entry at i)
                    insertPosition = i + 1;
                    
                    // Count how many entries already exist for this slot (to set continuation bits correctly)
                    uint32_t j = i + 1;
                    while (j < *elementCount) {
                        size_t jEntryBitOffset = j * bitsPerEntry;
                        size_t jByteIdx = jEntryBitOffset / 8;
                        size_t jBitIdx = jEntryBitOffset % 8;
                        uint8_t jContinuation = ((*targetArray)[jByteIdx] >> jBitIdx) & 1;
                        entriesForThisSlot++;
                        if (jContinuation == 1) {
                            break;  // End of slot sequence (slot boundary)
                        }
                        j++;
                    }
                    break;
                }
            }
            insertPosition = i + 1;
        }
    }
    
    // Calculate new element count and capacity
    uint32_t newElementCount = *elementCount + 1;
    uint32_t capElementCount = RoundUpTo4(newElementCount);
    size_t newAllocSize = CalculateAllocationSize(capElementCount, bitsPerEntry);
    size_t currentAllocSize = CalculateAllocationSize(RoundUpTo4(*elementCount), bitsPerEntry);
    
    // Reallocate if needed
    if (newAllocSize > currentAllocSize) {
        uint8_t* newArray = static_cast<uint8_t*>(std::realloc(*targetArray, newAllocSize));
        if (newArray == nullptr) {
            UnlockChunk(chunkIdx);
            return; // Allocation failure
        }
        *targetArray = newArray;
        
        // Zero out newly allocated bytes
        if (newAllocSize > currentAllocSize) {
            std::memset(newArray + currentAllocSize, 0, newAllocSize - currentAllocSize);
        }
    }
    
    // Shift entries after insertion point to the right by one entry
    if (insertPosition < *elementCount) {
        size_t srcBitOffset = insertPosition * bitsPerEntry;
        size_t dstBitOffset = (insertPosition + 1) * bitsPerEntry;
        size_t numBitsToShift = (*elementCount - insertPosition) * bitsPerEntry;
        
        // Shift bits right (from src to dst)
        ShiftBitsRight(*targetArray, srcBitOffset, dstBitOffset, numBitsToShift);
        
        // Clear the insertion area (where we'll write the new entry)
        size_t insertBitOffset = insertPosition * bitsPerEntry;
        for (size_t i = 0; i < bitsPerEntry; i++) {
            size_t clearBitOffset = insertBitOffset + i;
            size_t byteIdx = clearBitOffset / 8;
            size_t bitIdx = clearBitOffset % 8;
            (*targetArray)[byteIdx] &= ~(1 << bitIdx);
        }
    }
    
    // Pack new entry at insertion position: [continuation_bit][lookahead_bits][value_bits][lookahead_consumed_bit]
    size_t entryBitOffset = insertPosition * bitsPerEntry;
    size_t bitPos = 0;
    
    // Pack continuation bit: 0 = continuation (more entries follow), 1 = slot boundary (last entry)
    // If bitmap bit was 0 before insertion → this is the first entry → continuation = 1 (slot boundary)
    // If bitmap bit was 1 before insertion → there are already entries → continuation = 0 (continuation)
    uint64_t newContinuation = continuationBit ? 0 : 1;
    
    // std::cerr << "[DEBUG Put] Packing entry at position " << insertPosition << ":" << std::endl;
    // std::cerr << "  - continuationBit (before insertion)=" << static_cast<int>(continuationBit) << " (0=slot was empty, 1=slot had entries)" << std::endl;
    // std::cerr << "  - newContinuation=" << newContinuation << " (0=continuation, 1=slot boundary)" << std::endl;
    // std::cerr << "  - lookahead=" << static_cast<int>(lookahead) << std::endl;
    // std::cerr << "  - value=" << value << std::endl;
    // std::cerr << "  - lookahead_consumed=0" << std::endl;
    // std::cerr << "  - entryBitOffset=" << entryBitOffset << std::endl;
    // std::cerr << std::flush;
    
    PackBits(*targetArray, entryBitOffset + bitPos, newContinuation, 1);
    bitPos += 1;
    
    // Pack lookahead
    PackBits(*targetArray, entryBitOffset + bitPos, lookahead, lookaheadBits_);
    bitPos += lookaheadBits_;
    
    // Pack value (truncated to valueBits_ width)
    uint64_t truncatedValue = value & ((1ULL << valueBits_) - 1);
    PackBits(*targetArray, entryBitOffset + bitPos, truncatedValue, valueBits_);
    bitPos += valueBits_;
    
    // Pack lookahead_consumed_bit (0 for new insertions)
    PackBits(*targetArray, entryBitOffset + bitPos, 0, 1);
    
    // When inserting at the start of a slot, we don't need to update any continuation bits:
    // - The new entry gets continuation=0 (if there are existing entries) or continuation=1 (if it's the first)
    // - The last entry in the slot (which has continuation=1) remains unchanged and is still the last entry
    
    // Update element count
    *elementCount = newElementCount;
    
    // std::cerr << "[DEBUG Put] After insertion:" << std::endl;
    // std::cerr << "  - insertPosition=" << insertPosition << std::endl;
    // std::cerr << "  - entriesForThisSlot=" << entriesForThisSlot << std::endl;
    // std::cerr << "  - continuationBit=" << continuationBit << std::endl;
    // std::cerr << "  - newContinuation=" << newContinuation << std::endl;
    // std::cerr << "  - lookahead=" << static_cast<int>(lookahead) << std::endl;
    // std::cerr << "  - value=" << value << std::endl;
    // std::cerr << "  - newElementCount=" << newElementCount << std::endl;
    // std::cerr << std::flush;

    UnlockChunk(chunkIdx);
}

size_t TRLMap::GetSerializedChunkSize(uint64_t chunkIdx) {
    if (chunkIdx >= numChunks_) return 0;
    std::cerr << "[LOCK] GetSerializedChunkSize acquiring chunk " << chunkIdx << "\n";
    LockChunk(chunkIdx);
    uint32_t ec = chunks_[chunkIdx].elementCount;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry_);
    UnlockChunk(chunkIdx);
    return TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + entryBytes;
}

size_t TRLMap::SerializeChunk(uint64_t chunkIdx, uint8_t* out, size_t outCapacity) {
    if (chunkIdx >= numChunks_) return 0;
    if (out == nullptr && outCapacity == 0) return GetSerializedChunkSize(chunkIdx);
    std::cerr << "[LOCK] SerializeChunk acquiring chunk " << chunkIdx << "\n";
    LockChunk(chunkIdx);
    const Chunk& chunk = chunks_[chunkIdx];
    uint32_t ec = chunk.elementCount;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry_);
    size_t totalSize = TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + entryBytes;
    if (outCapacity < totalSize) {
        UnlockChunk(chunkIdx);
        return 0;
    }
    WriteUint64LE(out, chunkIdx);
    out[8] = static_cast<uint8_t>(bitsPerEntry_);
    WriteUint32LE(out + 9, ec);
    size_t bitmapOffset = chunkIdx * TRLMAP_CHUNK_BITMAP_BYTES;
    if (bitmap_ != nullptr && bitmapOffset + TRLMAP_CHUNK_BITMAP_BYTES <= bitmapSize_) {
        std::memcpy(out + TRLMAP_CHUNK_HEADER_SIZE, bitmap_ + bitmapOffset, TRLMAP_CHUNK_BITMAP_BYTES);
    } else {
        std::memset(out + TRLMAP_CHUNK_HEADER_SIZE, 0, TRLMAP_CHUNK_BITMAP_BYTES);
    }
    if (entryBytes > 0 && chunk.entries != nullptr) {
        std::memcpy(out + TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES, chunk.entries, entryBytes);
    }
    UnlockChunk(chunkIdx);
    return totalSize;
}

bool TRLMap::DeserializeChunk(uint64_t chunkIdx, const uint8_t* data, size_t dataLen) {
    if (chunkIdx >= numChunks_ || data == nullptr ||
        dataLen < TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES) return false;
    uint64_t storedChunkIdx = ReadUint64LE(data);
    uint8_t bitsPerEntry = data[8];
    uint32_t ec = ReadUint32LE(data + 9);
    if (storedChunkIdx != chunkIdx || static_cast<uint32_t>(bitsPerEntry) != bitsPerEntry_) return false;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry_);
    if (dataLen < TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES + entryBytes) return false;
    std::cerr << "[LOCK] DeserializeChunk acquiring chunk " << chunkIdx << "\n";
    LockChunk(chunkIdx);
    Chunk& chunk = chunks_[chunkIdx];
    size_t bitmapOffset = chunkIdx * TRLMAP_CHUNK_BITMAP_BYTES;
    if (bitmap_ != nullptr && bitmapOffset + TRLMAP_CHUNK_BITMAP_BYTES <= bitmapSize_) {
        std::memcpy(bitmap_ + bitmapOffset, data + TRLMAP_CHUNK_HEADER_SIZE, TRLMAP_CHUNK_BITMAP_BYTES);
    }
    if (ec == 0) {
        chunk.elementCount = 0;
        UnlockChunk(chunkIdx);
        return true;
    }
    size_t neededCap = entryBytes;
    size_t currentCap = chunk.entries ? CalculateAllocationSize(chunk.elementCount, bitsPerEntry_) : 0;
    if (neededCap > currentCap) {
        uint8_t* newPtr = static_cast<uint8_t*>(std::realloc(chunk.entries, neededCap));
        if (newPtr == nullptr) {
            UnlockChunk(chunkIdx);
            return false;
        }
        chunk.entries = newPtr;
    }
    std::memcpy(chunk.entries, data + TRLMAP_CHUNK_HEADER_SIZE + TRLMAP_CHUNK_BITMAP_BYTES, entryBytes);
    chunk.elementCount = ec;
    UnlockChunk(chunkIdx);
    return true;
}

void TRLMap::DumpChunk(uint64_t chunkIdx) {
    if (chunkIdx >= numChunks_) {
        // std::cerr << "[DUMP] Invalid chunk index: " << chunkIdx << std::endl;
        return;
    }
    
    std::cerr << "[LOCK] DumpChunk acquiring chunk " << chunkIdx << "\n";
    LockChunk(chunkIdx);
    
    Chunk& chunk = chunks_[chunkIdx];
    uint8_t* targetArray = chunk.entries;
    uint32_t elementCount = chunk.elementCount;
    uint32_t bitsPerEntry = bitsPerEntry_;
    
    // std::cerr << "[DUMP] Chunk " << chunkIdx << ":" << std::endl;
    // std::cerr << "  elementCount=" << elementCount << std::endl;
    // std::cerr << "  bitsPerEntry=" << bitsPerEntry << std::endl;
    
    if (targetArray == nullptr || elementCount == 0) {
        // std::cerr << "  (empty chunk)" << std::endl;
        UnlockChunk(chunkIdx);
        return;
    }
    
    // std::cerr << "  Entries:" << std::endl;
    for (uint32_t i = 0; i < elementCount; i++) {
        size_t entryBitOffset = i * bitsPerEntry;
        
        // Unpack continuation bit
        uint64_t continuation = UnpackBits(targetArray, entryBitOffset, 1);
        size_t bitPos = 1;
        
        // Unpack lookahead
        uint64_t entryLookahead = UnpackBits(targetArray, entryBitOffset + bitPos, lookaheadBits_);
        bitPos += lookaheadBits_;
        
        // Unpack value
        uint64_t entryValue = UnpackBits(targetArray, entryBitOffset + bitPos, valueBits_);
        bitPos += valueBits_;
        
        // Unpack lookahead_consumed_bit
        uint64_t consumed = UnpackBits(targetArray, entryBitOffset + bitPos, 1);
        
        // std::cerr << "    Entry " << i << ": continuation=" << continuation 
        //           << " lookahead=" << entryLookahead 
        //           << " value=" << entryValue
        //           << " consumed=" << consumed << std::endl;
        (void)continuation;
        (void)entryLookahead;
        (void)entryValue;
        (void)consumed;
    }
    // std::cerr << std::flush;
    
    UnlockChunk(chunkIdx);
}

/* TEMPORARILY COMMENTED OUT FOR TESTING
void TRLMap::HandleCompaction(const uint8_t* key, size_t keyLen,
                              const uint16_t* oldBucketIDs, size_t oldBucketIDCount,
                              uint16_t newBucketID) {
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (8 - lookaheadConsumed_))) % (1ULL << (8 - lookaheadConsumed_)));
    uint64_t bitOffset = slot % 1024;
    
    uint64_t chunkIdx = slot >> 10;
    LockChunk(chunkIdx);
    
    // Check if bitmap bit is set - if not, return (not found)
    if ((bitmap_[slot / 8] & (1 << (slot % 8))) == 0) {
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Get chunk data
    uint8_t* chunk = chunks_[chunkIdx].data;
    if (chunk == nullptr) {
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Count bits set to 1 in global bitmap for this chunk up to bit offset
    uint64_t chunkStartSlot = chunkIdx * 1024;
    uint64_t startByte = chunkStartSlot / 8;
    uint64_t endSlot = chunkStartSlot + bitOffset;
    uint64_t endByte = endSlot / 8;
    uint64_t endBitPos = endSlot % 8;
    
    int count = 0;
    // Count full bytes
    for (uint64_t i = startByte; i < endByte; i++) {
        count += PopCount8(bitmap_[i]);
    }
    // Count bits in the last byte up to endBitPos
    uint8_t lastByte = bitmap_[endByte];
    uint8_t lastByteStripped = lastByte & (0xFF >> (7 - endBitPos));
    count += PopCount8(lastByteStripped);
    
    // Advance to the starting position of the entries mapping to the key's slot
    int countCovered = 0;
    uint16_t entriesCovered = 0;
    size_t i = 2;
    while (countCovered < count - 1) {
        int continuation = (chunk[i] & 0b01000000) >> 6;
        countCovered += (1 - continuation);
        // Advance by 3 if it is a 2-byte entry, 2 otherwise
        i += 2 + ((chunk[i] & 0b10000000) >> 7);
        entriesCovered++;
    }
    
    uint16_t numEntries = ReadUint16BE(chunk);
    size_t entryBytesOffset = chunks_[chunkIdx].size - ((numEntries + 7) / 8);
    uint8_t* entryBytes = chunk + entryBytesOffset;
    
    // Save insert point before iterating
    size_t insertPoint = i;
    
    // Iterate through the entries to zero out old bucket IDs
    bool stop = false;
    uint16_t currentEntriesCovered = entriesCovered;
    
    while (!stop && i < chunks_[chunkIdx].size - ((numEntries + 7) / 8)) {
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        stop = ((chunk[i] & 0b01000000) >> 6) == 0;
        
        uint8_t lookaheadConsumed = (entryBytes[currentEntriesCovered / 8] >> (currentEntriesCovered % 8)) & 1;
        
        // Check if lookahead matches
        if ((chunk[i + size] << lookaheadConsumed) == (lookahead << lookaheadConsumed)) {
            // Extract value
            uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                             static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
            
            // Check if value is in oldBucketIDs array
            bool found = false;
            for (size_t j = 0; j < oldBucketIDCount; j++) {
                if (oldBucketIDs[j] == value) {
                    found = true;
                    break;
                }
            }
            
            if (found) {
                // Zero out the entry: clear bits 0-5 of chunk[i] and chunk[i+1] if size == 2
                chunk[i] &= 0b11000000;  // Keep only continuation and size bits
                if (size == 2) {
                    chunk[i + 1] = 0;  // Clear low byte
                }
            }
        }
        
        i += size + 1;
        currentEntriesCovered++;
    }
    
    // Skip insertion if new bucket ID is 0
    if (newBucketID == 0) {
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Insert new bucket ID entry
    int sizeToPut = 2;
    bool isSmall = newBucketID > 63;
    if (isSmall) {
        sizeToPut = 3;
    }
    
    int extraSize = static_cast<int>((numEntries + 8) / 8 - (numEntries + 7) / 8);
    
    size_t currentSize = chunks_[chunkIdx].size;
    
    if (currentSize + sizeToPut + extraSize > chunks_[chunkIdx].capacity) {
        // Reallocate chunk
        size_t newSize = currentSize + sizeToPut + extraSize;
        chunks_[chunkIdx].capacity = RoundUpTo16(newSize);
        uint8_t* newChunk = static_cast<uint8_t*>(std::realloc(chunk, chunks_[chunkIdx].capacity));
        if (newChunk == nullptr) {
            UnlockChunk(chunkIdx);
            return;
        }
        
        if (newChunk != chunk) {
            chunk = newChunk;
            chunks_[chunkIdx].data = chunk;
        }
        
        // Move data after insertion point
        std::memmove(chunk + insertPoint + sizeToPut, chunk + insertPoint, currentSize - insertPoint);
        
        // Insert new entry with continuation bit set (0b01000000)
        if (isSmall) {
            WriteUint16BE(chunk + insertPoint, newBucketID);
            chunk[insertPoint] |= 0b01000000 | 0b10000000;  // continuation + size bit
            chunk[insertPoint + 2] = lookahead;
        } else {
            chunk[insertPoint] = static_cast<uint8_t>(newBucketID) | 0b01000000;  // continuation bit
            chunk[insertPoint + 1] = lookahead;
        }
        
        chunks_[chunkIdx].size = newSize;
    } else {
        // Extend chunk in place
        size_t newSize = currentSize + sizeToPut + extraSize;
        
        // Shift data after insertion point to the right
        std::memmove(chunk + insertPoint + sizeToPut, chunk + insertPoint, currentSize - insertPoint);
        
        // Insert new entry with continuation bit set
        if (isSmall) {
            WriteUint16BE(chunk + insertPoint, newBucketID);
            chunk[insertPoint] |= 0b01000000 | 0b10000000;  // continuation + size bit
            chunk[insertPoint + 2] = lookahead;
        } else {
            chunk[insertPoint] = static_cast<uint8_t>(newBucketID) | 0b01000000;  // continuation bit
            chunk[insertPoint + 1] = lookahead;
        }
        
        chunks_[chunkIdx].size = newSize;
    }
    
    // Shift bits for lookahead consumption tracking to the right
    entryBytesOffset = chunks_[chunkIdx].size - ((numEntries + 8) / 8);
    entryBytes = chunk + entryBytesOffset;
    size_t entryBytesLen = (numEntries + 8) / 8;
    
    // Use stack buffer for small sizes, heap for large sizes
    const size_t STACK_BUFFER_SIZE = 256;
    uint8_t stackBuffer[STACK_BUFFER_SIZE];
    uint8_t* newEntryBytes;
    bool useStack = entryBytesLen <= STACK_BUFFER_SIZE;
    
    if (useStack) {
        newEntryBytes = stackBuffer;
        std::memset(newEntryBytes, 0, entryBytesLen);
    } else {
        newEntryBytes = static_cast<uint8_t*>(std::malloc(entryBytesLen));
        if (newEntryBytes == nullptr) {
            UnlockChunk(chunkIdx);
            return;
        }
        std::memset(newEntryBytes, 0, entryBytesLen);
    }
    
    // Copy bits before entriesCovered
    std::memcpy(newEntryBytes, entryBytes, entriesCovered / 8);
    // Zero out the bit corresponding to the new entry (at entriesCovered position)
    newEntryBytes[entriesCovered / 8] &= ~(1 << (entriesCovered % 8));
    // Shift bits after entriesCovered to the right
    for (uint16_t j = entriesCovered; j < numEntries; j++) {
        uint8_t entryBit = (entryBytes[j / 8] >> (j % 8)) & 1;
        newEntryBytes[(j + 1) / 8] |= entryBit << ((j + 1) % 8);
    }
    
    std::memcpy(entryBytes, newEntryBytes, entryBytesLen);
    
    if (!useStack) {
        std::free(newEntryBytes);
    }
    
    // Update numEntries
    WriteUint16BE(chunk, numEntries + 1);
    
    UnlockChunk(chunkIdx);
}
*/

/* TEMPORARILY COMMENTED OUT FOR TESTING
void TRLMap::CleanupChunk(uint64_t chunkIdx) {
    LockChunk(chunkIdx);
    
    if (chunks_[chunkIdx].data == nullptr) {
        UnlockChunk(chunkIdx);
        return; // Chunk already empty
    }
    
    uint8_t* chunk = chunks_[chunkIdx].data;
    
    uint16_t numEntries = ReadUint16BE(chunk);
    
    // Build new chunk data, removing zeroed entries
    uint16_t newNumEntries = 0;
    size_t newChunkSize = 2;  // Start with 2 bytes for numEntries
    const size_t MAX_CHUNK_SIZE = chunks_[chunkIdx].capacity;
    uint8_t* newChunkData = static_cast<uint8_t*>(std::malloc(MAX_CHUNK_SIZE));
    if (newChunkData == nullptr) {
        UnlockChunk(chunkIdx);
        return; // Allocation failure
    }
    
    // Initialize numEntries to 0 (will be updated later)
    WriteUint16BE(newChunkData, 0);
    
    // Calculate size for new entryBytes (will be recalculated, but allocate max needed)
    size_t maxNewEntryBytesSize = (numEntries + 7) / 8;
    uint8_t* newEntryBytes = static_cast<uint8_t*>(std::malloc(maxNewEntryBytesSize));
    if (newEntryBytes == nullptr) {
        std::free(newChunkData);
        UnlockChunk(chunkIdx);
        return; // Allocation failure
    }
    std::memset(newEntryBytes, 0, maxNewEntryBytesSize);
    
    // Track which boundaries (bitmap positions) have entries
    // Each boundary corresponds to a slot in the bitmap
    // We need to track: boundary index -> has entries (before and after cleanup)
    std::vector<bool> boundariesHaveEntries;
    int currentBoundary = -1;
    
    // First pass: iterate through old entries to track boundaries
    for (size_t i = 2; i < chunks_[chunkIdx].size - ((numEntries + 7) / 8); ) {
        int continuation = (chunk[i] & 0b01000000) >> 6;
        if (continuation == 0) {
            // New boundary (new slot)
            currentBoundary++;
            if (static_cast<size_t>(currentBoundary) >= boundariesHaveEntries.size()) {
                boundariesHaveEntries.push_back(false);
            }
        }
        
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                         static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
        
        if (value != 0 && currentBoundary >= 0) {
            boundariesHaveEntries[currentBoundary] = true;
        }
        
        // Advance by 2 + (size bit): matches Go code i += 2 + int((chunk[i]&0b10000000)>>7)
        i += 2 + ((chunk[i] & 0b10000000) >> 7);
    }
    
    // Second pass: build new chunk and track which boundaries still have entries
    std::vector<bool> newBoundariesHaveEntries(boundariesHaveEntries.size(), false);
    currentBoundary = -1;
    
    // Iterate through all entries in the chunk again to build new chunk
    for (size_t i = 2; i < chunks_[chunkIdx].size - ((numEntries + 7) / 8); ) {
        int continuation = (chunk[i] & 0b01000000) >> 6;
        if (continuation == 0) {
            // New boundary (new slot)
            currentBoundary++;
        }
        
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                         static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
        
        if (value != 0) {
            // Entry is not zeroed, keep it
            if (newChunkSize + size + 1 > MAX_CHUNK_SIZE) {
                // Chunk too large, break
                break;
            }
            
            // Track that this boundary has entries in new chunk
            if (currentBoundary >= 0 && static_cast<size_t>(currentBoundary) < newBoundariesHaveEntries.size()) {
                newBoundariesHaveEntries[currentBoundary] = true;
            }
            
            // Copy entry to new chunk (matches Go: append(newChunkData, chunk[i], chunk[i+1], ...))
            newChunkData[newChunkSize] = chunk[i];
            newChunkData[newChunkSize + 1] = chunk[i + 1];
            if (size == 2) {
                newChunkData[newChunkSize + 2] = chunk[i + 2];
            }
            
            // Update entryBytes for this entry
            newEntryBytes[newNumEntries / 8] |= 1 << (newNumEntries % 8);
            
            newChunkSize += size + 1;
            newNumEntries++;
        }
        
        // Advance by 2 + (size bit): matches Go code i += 2 + int((chunk[i]&0b10000000)>>7)
        i += 2 + ((chunk[i] & 0b10000000) >> 7);
    }
    
    // If chunk is empty, deallocate it
    if (newNumEntries == 0) {
        std::free(chunks_[chunkIdx].data);
        chunks_[chunkIdx].data = nullptr;
        chunks_[chunkIdx].size = 0;
        chunks_[chunkIdx].capacity = 0;
        std::free(newChunkData);
        std::free(newEntryBytes);
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Calculate new entryBytes size
    size_t newEntryBytesSize = (newNumEntries + 7) / 8;
    size_t finalChunkSize = newChunkSize + newEntryBytesSize;
    
    // Reallocate if needed to fit entryBytes
    if (finalChunkSize > MAX_CHUNK_SIZE) {
        std::free(newChunkData);
        std::free(newEntryBytes);
        UnlockChunk(chunkIdx);
        return; // Can't fit
    }
    
    // Copy entryBytes to end of new chunk
    std::memcpy(newChunkData + newChunkSize, newEntryBytes, newEntryBytesSize);
    
    // Update numEntries
    WriteUint16BE(newChunkData, newNumEntries);
    
    // Free old chunk and update
    std::free(chunks_[chunkIdx].data);
    chunks_[chunkIdx].data = newChunkData;
    chunks_[chunkIdx].size = finalChunkSize;
    chunks_[chunkIdx].capacity = RoundUpTo16(finalChunkSize);
    
    // Reallocate to actual size if needed
    if (chunks_[chunkIdx].capacity > finalChunkSize) {
        uint8_t* resized = static_cast<uint8_t*>(std::realloc(newChunkData, chunks_[chunkIdx].capacity));
        if (resized != nullptr) {
            chunks_[chunkIdx].data = resized;
        }
    }
    
    std::free(newEntryBytes);
    
    // Zero out bits in global bitmap for positions that have no remaining entries
    // Map boundaries back to bitmap slots
    uint64_t chunkStartSlot = chunkIdx * 1024;
    int boundaryIndex = 0;
    
    // Count bits in bitmap to map boundaries to slots
    for (size_t slot = chunkStartSlot; slot < chunkStartSlot + 1024 && 
         static_cast<size_t>(boundaryIndex) < boundariesHaveEntries.size(); slot++) {
        // Check if this slot has a bit set in the bitmap
        if ((bitmap_[slot / 8] & (1 << (slot % 8))) != 0) {
            // This slot corresponds to boundaryIndex
            if (boundariesHaveEntries[boundaryIndex] && !newBoundariesHaveEntries[boundaryIndex]) {
                // This boundary had entries before but has none now - zero out the bit
                bitmap_[slot / 8] &= ~(1 << (slot % 8));
            }
            boundaryIndex++;
        }
    }
    
    UnlockChunk(chunkIdx);
}
*/

} // namespace axiom

