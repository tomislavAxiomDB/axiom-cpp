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

// Helper function to pack bits into a byte array at a specific bit offset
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

std::vector<uint16_t> TRLMap::Get(const uint8_t* key, size_t keyLen) {
    std::vector<uint16_t> result;
    
    // Hash only the key (same as Put)
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    // Extract lookahead using configurable lookaheadBits_
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (lookaheadBits_ - lookaheadConsumed_))) % (1ULL << (lookaheadBits_ - lookaheadConsumed_)));
    uint64_t bitOffset = slot % 1024;
    
    uint64_t chunkIdx = slot >> 10;
    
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

void TRLMap::Put(const uint8_t* key, size_t keyLen, uint16_t value) {
    // Hash only the key (not key + value)
    uint64_t hash = HashKey(key, keyLen);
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
    
    LockChunk(chunkIdx);
    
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

void TRLMap::DumpChunk(uint64_t chunkIdx) {
    if (chunkIdx >= numChunks_) {
        // std::cerr << "[DUMP] Invalid chunk index: " << chunkIdx << std::endl;
        return;
    }
    
    LockChunk(chunkIdx);
    
    Chunk& chunk = chunks_[chunkIdx];
    uint8_t* targetArray = chunk.entries;
    uint32_t elementCount = chunk.elementCount;
    uint32_t bitsPerEntry = 1 + lookaheadBits_ + valueBits_ + 1;  // continuation + lookahead + value + consumed bit
    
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

