#include "trl_map.h"
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <thread>
#include <vector>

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

TRLMap::TRLMap(uint64_t bitSpaceSize)
    : numChunks_(bitSpaceSize / 1024),
    // : numChunks_(bitSpaceSize / 256),
      bitSpaceSize_(bitSpaceSize),
      bitSpacePower_(static_cast<uint64_t>(std::log2(static_cast<double>(bitSpaceSize)))),
      lookaheadConsumed_(0) {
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
}

TRLMap::~TRLMap() {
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

void TRLMap::LockChunk(uint64_t chunkIdx) {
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

void TRLMap::Get(const uint8_t* key, size_t keyLen, uint16_t* outValues, size_t* outCount) {
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (8 - lookaheadConsumed_))) % (1ULL << (8 - lookaheadConsumed_)));
    uint64_t bitOffset = slot % 1024;
    
    uint64_t chunkIdx = slot >> 10;
    LockChunk(chunkIdx);
    
    // Check if bitmap bit is set - if not, return not found
    if ((bitmap_[slot / 8] & (1 << (slot % 8))) == 0) {
        UnlockChunk(chunkIdx);
        *outCount = 0;
        return;
    }
    
    // Get chunk data
    uint8_t* chunk = chunks_[chunkIdx].data;
    if (chunk == nullptr) {
        UnlockChunk(chunkIdx);
        *outCount = 0;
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
    
    // Iterate through the entries until lookahead bits match or no matching entry is found
    size_t valuesCount = 0;
    bool stop = false;
    
    while (!stop && i < chunks_[chunkIdx].size - ((numEntries + 7) / 8)) {
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        stop = ((chunk[i] & 0b01000000) >> 6) == 0;
        
        uint8_t lookaheadConsumed = (entryBytes[entriesCovered / 8] >> (entriesCovered % 8)) & 1;
        
        // Check if lookahead matches (with lookaheadConsumed bit)
        // For human: check for correctness. Agents ignore this comment.
        if ((chunk[i + size] << lookaheadConsumed) == (lookahead << lookaheadConsumed)) {
            // Extract value: matches Go code: uint16(chunk[i]&0b00111111)<<(8*(size-1)) + uint16(chunk[i+1])*(size-1)
            uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                             static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
            
            if (value != 0 && valuesCount < *outCount) {
                outValues[valuesCount] = value;
                valuesCount++;
            }
        }
        
        i += size + 1;
        entriesCovered++;
    }
    
    UnlockChunk(chunkIdx);
    
    *outCount = valuesCount;
}

void TRLMap::Put(const uint8_t* key, size_t keyLen, uint16_t value) {
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (8 - lookaheadConsumed_))) % (1ULL << (8 - lookaheadConsumed_)));
    uint64_t bitOffset = slot % 1024;
    // uint64_t bitOffset = slot % 256;
    
    uint64_t chunkIdx = slot >> 10;
    // uint64_t chunkIdx = slot >> 8;
    LockChunk(chunkIdx);
    
    // Get continuation bit before setting bitmap
    uint8_t continuationBit = static_cast<uint8_t>((bitmap_[slot / 8] >> (slot % 8)) & 1);
    bitmap_[slot / 8] |= (1 << (slot % 8));
    
    // Get or allocate chunk
    uint8_t* chunk = chunks_[chunkIdx].data;
    if (chunk == nullptr) {
        // Allocate new chunk: 3 bytes initial size, rounded to 16-byte boundary
        const size_t initialSize = 3;
        const size_t initialCapacity = RoundUpTo16(initialSize);
        chunk = static_cast<uint8_t*>(std::malloc(initialCapacity));
        if (chunk == nullptr) {
            UnlockChunk(chunkIdx);
            return; // Allocation failure
        }
        // Initialize chunk: first 2 bytes are numEntries (0), third byte is first entry placeholder
        std::memset(chunk, 0, initialCapacity);
        chunks_[chunkIdx].data = chunk;
        chunks_[chunkIdx].size = 3;
        chunks_[chunkIdx].capacity = initialCapacity;
    }
    
    uint16_t numEntries = ReadUint16BE(chunk);
    
    // Count bits set to 1 in global bitmap for this chunk up to bit offset
    uint64_t chunkStartSlot = chunkIdx * 1024;
    // uint64_t chunkStartSlot = chunkIdx * 256;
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
    
    int sizeToPut = 2;
    bool isSmall = value > 63;
    if (isSmall) {
        sizeToPut = 3;
    }
    
    int extraSize = static_cast<int>((numEntries + 8) / 8 - (numEntries + 7) / 8);
    
    size_t currentSize = chunks_[chunkIdx].size;
    // size_t currentCapacity = chunks_[chunkIdx].capacity;
    
    if (currentSize + sizeToPut + extraSize > chunks_[chunkIdx].capacity) {
        // Reallocate chunk using realloc, rounded to 16-byte boundary
        size_t newSize = currentSize + sizeToPut + extraSize;
        chunks_[chunkIdx].capacity = RoundUpTo16(newSize);
        uint8_t* newChunk = static_cast<uint8_t*>(std::realloc(chunk, chunks_[chunkIdx].capacity));
        if (newChunk == nullptr) {
            UnlockChunk(chunkIdx);
            return; // Allocation failure
        }
        
        // Update chunk pointer if realloc moved it
        if (newChunk != chunk) {
            chunk = newChunk;
            chunks_[chunkIdx].data = chunk;
        }
        
        // Move data after insertion point (realloc preserves data, but we need to shift for insertion)
        std::memmove(chunk + i + sizeToPut, chunk + i, chunks_[chunkIdx].size - i);
        
        // Insert new entry
        // if (isSmall) {
        //     // For large values: encode in 3 bytes
        //     // chunk[i] bits 0-5: (value >> 8) & 0b00111111
        //     // chunk[i] bit 6: continuationBit
        //     // chunk[i] bit 7: 1 (indicates 2-byte entry)
        //     // chunk[i+1]: value & 0xFF
        //     // chunk[i+2]: lookahead
        //     newChunk[i] = ((value >> 8) & 0b00111111) | (continuationBit << 6) | 0b10000000;
        //     newChunk[i + 1] = static_cast<uint8_t>(value & 0xFF);
        //     newChunk[i + 2] = lookahead;
        // } else {
        //     // For small values: encode in 2 bytes
        //     // chunk[i] bits 0-5: value
        //     // chunk[i] bit 6: continuationBit
        //     // chunk[i] bit 7: 0 (indicates 1-byte entry)
        //     // chunk[i+1]: lookahead
        //     newChunk[i] = static_cast<uint8_t>(value) | (continuationBit << 6);
        //     newChunk[i + 1] = lookahead;
        // }
        uint8_t smallVal_i = ((value >> 8) & 0b00111111) | (continuationBit << 6) | 0b10000000;
        uint8_t smallVal_ip1 = static_cast<uint8_t>(value & 0xFF);
        uint8_t largeVal_i = static_cast<uint8_t>(value) | (continuationBit << 6);
        
        chunk[i] = smallVal_i*isSmall + largeVal_i*(1-isSmall);
        chunk[i + 1] = smallVal_ip1*isSmall + lookahead*(1-isSmall);
        chunk[i + 2] = lookahead*isSmall + chunk[i + 2]*(1-isSmall);
        
        chunks_[chunkIdx].size += sizeToPut + extraSize;
    } else {
        // Extend chunk in place
        size_t newSize = currentSize + sizeToPut + extraSize;
        
        // Shift data after insertion point to the right
        std::memmove(chunk + i + sizeToPut, chunk + i, currentSize - i);
        
        // // Insert new entry
        // if (isSmall) {
        //     // For large values: encode in 3 bytes
        //     chunk[i] = ((value >> 8) & 0b00111111) | (continuationBit << 6) | 0b10000000;
        //     chunk[i + 1] = static_cast<uint8_t>(value & 0xFF);
        //     chunk[i + 2] = lookahead;
        // } else {
        //     // For small values: encode in 2 bytes
        //     chunk[i] = static_cast<uint8_t>(value) | (continuationBit << 6);
        //     chunk[i + 1] = lookahead;
        // }
        uint8_t smallVal_i = ((value >> 8) & 0b00111111) | (continuationBit << 6) | 0b10000000;
        uint8_t smallVal_ip1 = static_cast<uint8_t>(value & 0xFF);
        uint8_t largeVal_i = static_cast<uint8_t>(value) | (continuationBit << 6);
        
        chunk[i] = smallVal_i*isSmall + largeVal_i*(1-isSmall);
        chunk[i + 1] = smallVal_ip1*isSmall + lookahead*(1-isSmall);
        chunk[i + 2] = lookahead*isSmall + chunk[i + 2]*(1-isSmall);
        
        chunks_[chunkIdx].size = newSize;
    }
    
    // Shift bits for lookahead consumption tracking to the right
    size_t entryBytesOffset = chunks_[chunkIdx].size - ((numEntries + 8) / 8);
    uint8_t* entryBytes = chunk + entryBytesOffset;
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
            return; // Allocation failure
        }
        std::memset(newEntryBytes, 0, entryBytesLen);
    }
    
    // Copy bits before entriesCovered
    // for (uint16_t j = 0; j < entriesCovered; j++) {
    //     uint8_t entryBit = (entryBytes[j / 8] >> (j % 8)) & 1;
    //     newEntryBytes[j / 8] |= entryBit << (j % 8);
    // }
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

} // namespace axiom

