#ifndef TRL_MAP_H
#define TRL_MAP_H

#include <cstdint>
#include <cstdlib>
#include <string>
#include <atomic>
#include <vector>
#include <unordered_set>
#include <mutex>

namespace axiom {

// Chunk represents a 1024-bit region of the global bitmap
// Each chunk contains entry data with fixed-width entries
struct Chunk {
    uint8_t* entries;        // Raw pointer to entries array
    uint32_t elementCount;    // Number of entries
    
    Chunk() : entries(nullptr), elementCount(0) {}
    Chunk(const Chunk&) = delete;
    Chunk& operator=(const Chunk&) = delete;
    Chunk(Chunk&&) = default;
    Chunk& operator=(Chunk&&) = default;
    
    ~Chunk() {
        if (entries != nullptr) {
            std::free(entries);
        }
    }
};

// TRLMap represents a Temporally-Regenerative Lookahead map
// This is a chunked bitmap structure for efficient key-to-bucket mapping
class TRLMap {
public:
    // Constructor: creates a new TRL map with the given bit-space size
    // bitSpaceSize should be the smallest power of 2 >= number of keys
    // lookaheadBits specifies the number of lookahead bits (default: 8)
    // valueBits specifies the fixed bit width for values (default: 16)
    explicit TRLMap(uint64_t bitSpaceSize, uint8_t lookaheadBits = 8, uint8_t valueBits = 8);
    
    // Destructor - frees all allocated memory
    ~TRLMap();
    
    // Non-copyable
    TRLMap(const TRLMap&) = delete;
    TRLMap& operator=(const TRLMap&) = delete;
    
    // Non-movable (because we manage raw pointers)
    TRLMap(TRLMap&&) = delete;
    TRLMap& operator=(TRLMap&&) = delete;
    
    // Get retrieves all values for the given key
    // Returns a vector of all values stored for the key
    std::vector<uint16_t> Get(const uint8_t* key, size_t keyLen);
    
    // Put inserts or updates a value in the TRL map for the given key
    void Put(const uint8_t* key, size_t keyLen, uint16_t value);
    
    // Debug function to dump chunk contents
    void DumpChunk(uint64_t chunkIdx);
    
    // HandleCompaction updates the TRL map during compaction
    // It zeros out old entries for the given key's old bucket IDs and inserts a new entry
    // TEMPORARILY COMMENTED OUT FOR TESTING
    // void HandleCompaction(const uint8_t* key, size_t keyLen,
    //                      const uint16_t* oldBucketIDs, size_t oldBucketIDCount,
    //                      uint16_t newBucketID);
    
    // CleanupChunk removes zeroed entries from a chunk and zeros out bitmap positions
    // that have no remaining entries. If the chunk becomes empty, it is deallocated.
    // TEMPORARILY COMMENTED OUT FOR TESTING
    // void CleanupChunk(uint64_t chunkIdx);
    
    // Helper functions
    static uint64_t ChunkIndex(uint64_t hash);
    static uint64_t BitOffset(uint64_t hash);
    
private:
    // Global bitmap: tracks which slots have entries (1 bit per slot)
    uint8_t* bitmap_;       // Raw pointer to bitmap
    size_t bitmapSize_;     // Size of bitmap in bytes
    
    // Lock bitmap: one byte per chunk for locking (std::atomic<uint8_t>)
    // Kept separate from chunk data to avoid cache line pollution from lock CAS
    std::atomic<uint8_t>* lockBitmap_;
    
    // Global table: array of chunk data (one per 1024-bit region)
    Chunk* chunks_;         // Raw pointer to chunks array
    size_t numChunks_;      // Number of chunks
    
    // Number of bits in the bit-space (smallest power of 2 >= number of keys)
    uint64_t bitSpaceSize_;
    uint64_t bitSpacePower_;
    
    // Number of lookahead bits consumed
    uint64_t lookaheadConsumed_;
    
    // Configurable bit counts
    uint8_t lookaheadBits_;      // Total number of lookahead bits (default: 8)
    uint8_t valueBits_;          // Fixed bit width for values (default: 16)
    uint32_t bitsPerEntry_;      // Precomputed: 2 + lookaheadBits_ + valueBits_
    
    // Continuation bit mask vector for fast scanning
    // Precomputed mask pattern that repeats every LCM(bitsPerEntry, 64) bits
    std::vector<uint64_t> continuationBitMask_;
    
    // Helper function to compute hash of a key
    uint64_t HashKey(const uint8_t* key, size_t keyLen) const;
    
    // Helper function to compute LCM
    static uint64_t LCM(uint64_t a, uint64_t b);
    
    // Helper function to generate continuation bit mask vector
    void GenerateContinuationBitMask();
    
    // Helper functions for locking/unlocking chunks
    void LockChunk(uint64_t chunkIdx);
    void UnlockChunk(uint64_t chunkIdx);
};

} // namespace axiom

#endif // TRL_MAP_H

