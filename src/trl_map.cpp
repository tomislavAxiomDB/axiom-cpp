#include "trl_map.h"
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

namespace axiom {

TRLMap::TRLMap(uint64_t bitSpaceSize, uint8_t lookaheadBits, uint8_t valueBits)
    : numChunks_(bitSpaceSize / 1024),
    // : numChunks_(bitSpaceSize / 256),
      bitSpaceSize_(bitSpaceSize),
      bitSpacePower_(static_cast<uint64_t>(std::log2(static_cast<double>(bitSpaceSize)))),
      lookaheadConsumed_(0),
      lookaheadBits_(lookaheadBits),
      valueBits_(valueBits) {
    // Allocate global bitmap
    bitmapSize_ = bitSpaceSize / 8;
    bitmap_ = static_cast<uint8_t*>(std::malloc(bitmapSize_));
    if (bitmap_ == nullptr) {
        // Handle allocation failure
        return;
    }
    std::memset(bitmap_, 0, bitmapSize_);
    
    // Allocate lock bitmap (one byte per chunk, separate from chunk data
    // to avoid cache line pollution when CAS dirties the lock byte)
    lockBitmap_ = static_cast<std::atomic<uint8_t>*>(std::malloc(sizeof(std::atomic<uint8_t>) * numChunks_));
    if (lockBitmap_ == nullptr) {
        std::free(bitmap_);
        bitmap_ = nullptr;
        return;
    }
    for (size_t i = 0; i < numChunks_; ++i) {
        new (&lockBitmap_[i]) std::atomic<uint8_t>(0);
    }
    
    // Allocate chunks array
    chunks_ = static_cast<Chunk*>(std::malloc(sizeof(Chunk) * numChunks_));
    if (chunks_ == nullptr) {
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
    
    // Precompute bits per entry: [continuation(1)][lookahead(N)][value(M)][consumed(1)]
    bitsPerEntry_ = 2 + lookaheadBits_ + valueBits_;
    
    // Generate continuation bit mask vector for fast scanning
    GenerateContinuationBitMask();
}

TRLMap::~TRLMap() {
    if (chunks_ != nullptr) {
        for (size_t i = 0; i < numChunks_; ++i) {
            chunks_[i].~Chunk();
        }
        std::free(chunks_);
    }
    if (lockBitmap_ != nullptr) {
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
    uint32_t bitsPerEntry = bitsPerEntry_;
    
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
    // Spinlock: try to acquire lock (CAS from 0 to 1)
    uint8_t expected = 0;
    while (!lockBitmap_[chunkIdx].compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
        expected = 0;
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
    lockBitmap_[chunkIdx].store(0, std::memory_order_release);
}

// Helper function to pack bits into a byte array at a specific bit offset
// Optimized: single memcpy load + register mask-OR + single memcpy store
static inline void PackBits(uint8_t* data, size_t bitOffset, uint64_t value, uint32_t numBits) {
    size_t byteIdx    = bitOffset / 8;
    size_t bitIdx     = bitOffset % 8;
    size_t totalBytes = (bitIdx + numBits + 7) / 8;
    
    uint64_t word = 0;
    std::memcpy(&word, data + byteIdx, totalBytes);
    
    uint64_t mask = ((1ULL << numBits) - 1) << bitIdx;
    uint64_t val  = (value & ((1ULL << numBits) - 1)) << bitIdx;
    word = (word & ~mask) | val;
    
    std::memcpy(data + byteIdx, &word, totalBytes);
}

// Helper function to unpack bits from a byte array at a specific bit offset
// Optimized: single memcpy + shift/mask (no loop)
static inline uint64_t UnpackBits(const uint8_t* data, size_t bitOffset, uint32_t numBits) {
    size_t byteIdx    = bitOffset / 8;
    size_t bitIdx     = bitOffset % 8;
    size_t totalBytes = (bitIdx + numBits + 7) / 8;
    uint64_t word = 0;
    std::memcpy(&word, data + byteIdx, totalBytes);
    return (word >> bitIdx) & ((1ULL << numBits) - 1);
}

std::vector<uint16_t> TRLMap::Get(const uint8_t* key, size_t keyLen) {
    std::vector<uint16_t> result;
    
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    uint64_t chunkIdx = slot >> 10;
    
    // Prefetch lock byte, bitmap region (2 cache lines), and chunk struct
    __builtin_prefetch(&lockBitmap_[chunkIdx], 1, 3);
    __builtin_prefetch(bitmap_ + chunkIdx * 128, 0, 3);
    __builtin_prefetch(bitmap_ + chunkIdx * 128 + 64, 0, 3);
    __builtin_prefetch(&chunks_[chunkIdx], 0, 3);
    
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (lookaheadBits_ - lookaheadConsumed_))) & ((1ULL << (lookaheadBits_ - lookaheadConsumed_)) - 1));
    uint64_t bitOffset = slot & 0x3FF;
    
    LockChunk(chunkIdx);
    
    // Check if bitmap bit is set - if not, return empty result
    bool bitmapSet = (bitmap_[slot / 8] & (1 << (slot % 8))) != 0;
    
    if (bitmapSet) {
        // Get target array
        uint8_t* targetArray = chunks_[chunkIdx].entries;
        uint32_t elementCount = chunks_[chunkIdx].elementCount;
        uint32_t bitsPerEntry = bitsPerEntry_;
            
            if (targetArray != nullptr && elementCount > 0) {
                // Prefetch entry data for upcoming scan (overlaps with popcount)
                __builtin_prefetch(targetArray, 0, 3);
                
                // Count set bits in chunk's bitmap region up to bitOffset
                int slotCount = 0;
                {
                    const uint64_t* bitmapWords = reinterpret_cast<const uint64_t*>(bitmap_ + chunkIdx * 128);
                    size_t fullWords = bitOffset >> 6;
                    size_t remainBits = bitOffset & 63;
                    for (size_t w = 0; w < fullWords; w++) {
                        slotCount += __builtin_popcountll(bitmapWords[w]);
                    }
                    if (remainBits > 0) {
                        slotCount += __builtin_popcountll(bitmapWords[fullWords] & ((1ULL << remainBits) - 1));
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
                size_t arraySizeBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
                
                // Track checkpoint for backtracking (avoid recounting from entry 0)
                uint32_t checkpointSlotsCovered = 0;
                size_t checkpointChunkIdx = 0;
                
                // Fast scan: process 64-bit chunks until we've covered >= slotCount slots
                size_t maskIdx = 0;
                for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
                    checkpointSlotsCovered = slotsCovered;
                    checkpointChunkIdx = fastChunkIdx;
                    
                    size_t byteOffset = fastChunkIdx * 8;
                    size_t bytesToRead = (byteOffset + 8 <= arraySizeBytes) ? 8 : arraySizeBytes - byteOffset;
                    
                    uint64_t dataWord = 0;
                    std::memcpy(&dataWord, targetArray + byteOffset, bytesToRead);
                    
                    uint64_t mask = continuationBitMask_[maskIdx];
                    if (++maskIdx >= maskVectorSize) maskIdx = 0;
                    
                    uint64_t slotBoundaries = dataWord & mask;
                    slotsCovered += __builtin_popcountll(slotBoundaries);
                }
                
                // Restore to checkpoint before the chunk that caused overshoot
                slotsCovered = checkpointSlotsCovered;
                // First entry whose continuation bit is at or after the checkpoint chunk boundary
                uint32_t startBacktrack = static_cast<uint32_t>((checkpointChunkIdx * 64 + bitsPerEntry - 1) / bitsPerEntry);
                if (startBacktrack > elementCount) {
                    startBacktrack = elementCount;
                }
                
                // Now scan one-by-one from startBacktrack to find exact position
                // std::cerr << "[DEBUG Get] key (len=" << keyLen << ") lookahead=" << static_cast<int>(lookahead) << " Starting fine-grained scan from entry " << startBacktrack << std::endl;
                
                // Precompute masks for entry field extraction (used by both branches)
                const uint64_t lookaheadMask = (1ULL << lookaheadBits_) - 1;
                const uint64_t valueMask = (1ULL << valueBits_) - 1;
                const uint32_t lookaheadShift = 1;
                const uint32_t valueShift = 1 + lookaheadBits_;
                
                // Special case: if slotCount is 0, we're looking for slot 0 (first slot)
                if (slotCount == 0) {
                    uint32_t j = 0;
                    size_t jBitOff = 0;
                    while (j < elementCount) {
                        uint64_t entryWord = UnpackBits(targetArray, jBitOff, bitsPerEntry);
                        
                        uint8_t jContinuation = entryWord & 1;
                        uint64_t entryLookahead = (entryWord >> lookaheadShift) & lookaheadMask;
                        
                        if (entryLookahead == lookahead) {
                            uint64_t entryValue = (entryWord >> valueShift) & valueMask;
                            result.push_back(static_cast<uint16_t>(entryValue));
                        }
                        
                        if (jContinuation == 1) {
                            break;
                        }
                        j++;
                        jBitOff += bitsPerEntry;
                    }
                } else {
                    size_t scanBitOff = static_cast<size_t>(startBacktrack) * bitsPerEntry;
                    for (uint32_t i = startBacktrack; i < elementCount; i++, scanBitOff += bitsPerEntry) {
                        size_t byteIdx = scanBitOff >> 3;
                        size_t bitIdx = scanBitOff & 7;
                        uint8_t entryContinuation = (targetArray[byteIdx] >> bitIdx) & 1;
                        
                        if (entryContinuation == 1) {
                            slotsCovered++;
                            
                            if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                                uint32_t j = i + 1;
                                size_t jBitOff = static_cast<size_t>(j) * bitsPerEntry;
                                while (j < elementCount) {
                                    uint64_t entryWord = UnpackBits(targetArray, jBitOff, bitsPerEntry);
                                    
                                    uint8_t jContinuation = entryWord & 1;
                                    uint64_t entryLookahead = (entryWord >> lookaheadShift) & lookaheadMask;
                                    
                                    if (entryLookahead == lookahead) {
                                        uint64_t entryValue = (entryWord >> valueShift) & valueMask;
                                        result.push_back(static_cast<uint16_t>(entryValue));
                                    }
                                    
                                    if (jContinuation == 1) {
                                        break;
                                    }
                                    j++;
                                    jBitOff += bitsPerEntry;
                                }
                                break;
                            }
                        }
                    }
                    
            }
        }
    }
    
    UnlockChunk(chunkIdx);
    return result;
}

// Shift a contiguous range of bits right within a byte array.
// Moves numBits bits starting at srcBitOffset to dstBitOffset (dst > src).
// Used to make room for inserting a new entry.
// Processes from right to left in 56-bit chunks using uint64_t loads/stores.
void ShiftBitsRight(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
    if (srcBitOffset == dstBitOffset || numBits == 0) {
        return;
    }
    
    // Byte-aligned fast path: use memmove when everything aligns to byte boundaries
    if ((srcBitOffset & 7) == 0 && (dstBitOffset & 7) == 0 && (numBits & 7) == 0) {
        std::memmove(data + dstBitOffset / 8, data + srcBitOffset / 8, numBits / 8);
        return;
    }
    
    // General case: process from right to left in 56-bit chunks.
    // 56 bits ensures that after sub-byte alignment (up to 7 bits), the value
    // still fits in a uint64_t (56 + 7 = 63 < 64).
    // Right-to-left order prevents overwriting unread source data since dst > src.
    size_t remaining = numBits;
    
    while (remaining > 0) {
        size_t chunk = (remaining > 56) ? 56 : remaining;
        remaining -= chunk;
        
        // Read 'chunk' bits from source starting at bit (srcBitOffset + remaining)
        size_t srcPos   = srcBitOffset + remaining;
        size_t srcByte  = srcPos / 8;
        size_t srcBit   = srcPos % 8;
        size_t srcBytes = (srcBit + chunk + 7) / 8;
        uint64_t srcWord = 0;
        std::memcpy(&srcWord, data + srcByte, srcBytes);
        uint64_t bits = (srcWord >> srcBit) & ((1ULL << chunk) - 1);
        
        // Write 'chunk' bits to destination starting at bit (dstBitOffset + remaining)
        size_t dstPos   = dstBitOffset + remaining;
        size_t dstByte  = dstPos / 8;
        size_t dstBit   = dstPos % 8;
        size_t dstBytes = (dstBit + chunk + 7) / 8;
        uint64_t dstWord = 0;
        std::memcpy(&dstWord, data + dstByte, dstBytes);
        uint64_t mask = ((1ULL << chunk) - 1) << dstBit;
        dstWord = (dstWord & ~mask) | (bits << dstBit);
        std::memcpy(data + dstByte, &dstWord, dstBytes);
    }
}

void TRLMap::Put(const uint8_t* key, size_t keyLen, uint16_t value) {
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    uint64_t chunkIdx = slot >> 10;
    
    // Prefetch lock byte, bitmap region (2 cache lines), and chunk struct
    __builtin_prefetch(&lockBitmap_[chunkIdx], 1, 3);
    __builtin_prefetch(bitmap_ + chunkIdx * 128, 1, 3);
    __builtin_prefetch(bitmap_ + chunkIdx * 128 + 64, 0, 3);
    __builtin_prefetch(&chunks_[chunkIdx], 0, 3);
    
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (lookaheadBits_ - lookaheadConsumed_))) & ((1ULL << (lookaheadBits_ - lookaheadConsumed_)) - 1));
    uint64_t bitOffset = slot & 0x3FF;
    
    LockChunk(chunkIdx);
    
    // Get continuation bit before setting bitmap
    uint8_t continuationBit = static_cast<uint8_t>((bitmap_[slot / 8] >> (slot % 8)) & 1);
    bitmap_[slot / 8] |= (1 << (slot % 8));
    
    // Entry format: [continuation_bit][lookahead_bits][value_bits][lookahead_consumed_bit]
    uint8_t** targetArray = &chunks_[chunkIdx].entries;
    uint32_t* elementCount = &chunks_[chunkIdx].elementCount;
    uint32_t bitsPerEntry = bitsPerEntry_;
    
    // Get or allocate target array if null
    if (__builtin_expect(*targetArray == nullptr, 0)) {
        // Allocate initial capacity (for 4 elements, rounded up)
        uint32_t initialCapElementCount = 4;
        size_t initialAllocSize = CalculateAllocationSize(initialCapElementCount, bitsPerEntry);
        *targetArray = static_cast<uint8_t*>(std::malloc(initialAllocSize));
        if (__builtin_expect(*targetArray == nullptr, 0)) {
            UnlockChunk(chunkIdx);
            return; // Allocation failure
        }
        std::memset(*targetArray, 0, initialAllocSize);
        *elementCount = 0;
    }
    
    // Prefetch entry data for upcoming scan (overlaps with popcount work)
    __builtin_prefetch(*targetArray, 0, 3);
    
    // Count set bits in chunk's bitmap region up to bitOffset
    int slotCount = 0;
    {
        const uint64_t* bitmapWords = reinterpret_cast<const uint64_t*>(bitmap_ + chunkIdx * 128);
        size_t fullWords = bitOffset >> 6;
        size_t remainBits = bitOffset & 63;
        for (size_t w = 0; w < fullWords; w++) {
            slotCount += __builtin_popcountll(bitmapWords[w]);
        }
        if (remainBits > 0) {
            slotCount += __builtin_popcountll(bitmapWords[fullWords] & ((1ULL << remainBits) - 1));
        }
    }
    
    // std::cerr << "[DEBUG Put] slotCount=" << slotCount << " bitOffset=" << bitOffset << " endBitPos=" << endBitPos << " startByte=" << startByte << " endByte=" << endByte << std::endl;
    
    // Find insertion position using optimized mask-based scanning
    uint32_t insertPosition = 0;
    uint32_t slotsCovered = 0;
    
    if (*elementCount == 0) {
        // No entries, insert at position 0
        insertPosition = 0;
    } else if (slotCount == 0) {
        // slotCount == 0 means we're inserting into slot 0 (first slot)
        insertPosition = 0;
    } else {
        // Fast scan using 64-bit mask operations
        size_t totalBits = static_cast<size_t>(*elementCount) * bitsPerEntry;
        size_t numUint64Chunks = (totalBits + 63) / 64;
        size_t maskVectorSize = continuationBitMask_.size();
        size_t arraySizeBytes = CalculateAllocationSize(*elementCount, bitsPerEntry);
        
        // Track checkpoint for backtracking (avoid recounting from entry 0)
        uint32_t checkpointSlotsCovered = 0;
        size_t checkpointChunkIdx = 0;
        
        size_t maskIdx = 0;
        for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
            checkpointSlotsCovered = slotsCovered;
            checkpointChunkIdx = fastChunkIdx;
            
            size_t byteOffset = fastChunkIdx * 8;
            size_t bytesToRead = (byteOffset + 8 <= arraySizeBytes) ? 8 : arraySizeBytes - byteOffset;
            
            uint64_t dataWord = 0;
            std::memcpy(&dataWord, *targetArray + byteOffset, bytesToRead);
            
            uint64_t mask = continuationBitMask_[maskIdx];
            if (++maskIdx >= maskVectorSize) maskIdx = 0;
            
            uint64_t slotBoundaries = dataWord & mask;
            slotsCovered += __builtin_popcountll(slotBoundaries);
        }
        
        // Restore to checkpoint before the chunk that caused overshoot
        slotsCovered = checkpointSlotsCovered;
        // First entry whose continuation bit is at or after the checkpoint chunk boundary
        uint32_t startBacktrack = static_cast<uint32_t>((checkpointChunkIdx * 64 + bitsPerEntry - 1) / bitsPerEntry);
        if (startBacktrack > *elementCount) {
            startBacktrack = *elementCount;
        }
        
        // Fine-grained scan from checkpoint to find exact position
        size_t scanBitOff = static_cast<size_t>(startBacktrack) * bitsPerEntry;
        for (uint32_t i = startBacktrack; i < *elementCount; i++, scanBitOff += bitsPerEntry) {
            size_t byteIdx = scanBitOff >> 3;
            size_t bitIdx = scanBitOff & 7;
            uint8_t entryContinuation = ((*targetArray)[byteIdx] >> bitIdx) & 1;
            
            if (entryContinuation == 1) {
                slotsCovered++;
                if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                    insertPosition = i + 1;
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
        if (__builtin_expect(newArray == nullptr, 0)) {
            UnlockChunk(chunkIdx);
            return; // Allocation failure
        }
        *targetArray = newArray;
        
        // Zero out newly allocated bytes
        std::memset(newArray + currentAllocSize, 0, newAllocSize - currentAllocSize);
    }
    
    // Shift entries after insertion point to the right by one entry
    if (insertPosition < *elementCount) {
        size_t srcBitOffset = insertPosition * bitsPerEntry;
        size_t dstBitOffset = (insertPosition + 1) * bitsPerEntry;
        size_t numBitsToShift = (*elementCount - insertPosition) * bitsPerEntry;
        
        ShiftBitsRight(*targetArray, srcBitOffset, dstBitOffset, numBitsToShift);
    }
    
    // Pack new entry at insertion position: [continuation_bit][lookahead_bits][value_bits][lookahead_consumed_bit]
    // Continuation: 1 = slot boundary (first/only entry), 0 = continuation (slot already had entries)
    uint64_t newContinuation = continuationBit ? 0 : 1;
    uint64_t truncatedValue = value & ((1ULL << valueBits_) - 1);
    
    // Compose entire entry in a register and write with a single PackBits call
    // PackBits uses mask operations that atomically clear and set bits, so no separate clearing needed
    uint64_t entry = newContinuation
        | (static_cast<uint64_t>(lookahead) << 1)
        | (truncatedValue << (1 + lookaheadBits_));
    // consumed bit is 0, implicitly covered by the bitsPerEntry-wide mask clearing
    
    size_t entryBitOffset = insertPosition * bitsPerEntry;
    PackBits(*targetArray, entryBitOffset, entry, bitsPerEntry);
    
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

void TRLMap::DumpChunk(uint64_t chunkIdx) {
    if (chunkIdx >= numChunks_) {
        // std::cerr << "[DUMP] Invalid chunk index: " << chunkIdx << std::endl;
        return;
    }
    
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

