#ifndef TRL_MAP_H
#define TRL_MAP_H

#include <cstdint>
#include <cstdlib>
#include <string>
#include <atomic>

namespace axiom {

// Chunk represents a 1024-bit region of the global bitmap
// Each chunk contains entry data and a lookahead consumed bitmap
struct Chunk {
    uint8_t* data;          // Raw pointer to chunk data
    uint32_t size;          // Current size of data
    uint32_t capacity;      // Allocated capacity
    
    Chunk() : data(nullptr), size(0), capacity(0) {}
    Chunk(const Chunk&) = delete;
    Chunk& operator=(const Chunk&) = delete;
    Chunk(Chunk&&) = default;
    Chunk& operator=(Chunk&&) = default;
    
    ~Chunk() {
        if (data != nullptr) {
            // Use standard free - chunk allocator uses malloc/realloc internally
            std::free(data);
        }
    }
};

// TRLMap represents a Temporally-Regenerative Lookahead map
// This is a chunked bitmap structure for efficient key-to-bucket mapping
class TRLMap {
public:
    // Constructor: creates a new TRL map with the given bit-space size
    // bitSpaceSize should be the smallest power of 2 >= number of keys
    explicit TRLMap(uint64_t bitSpaceSize);
    
    // Destructor - frees all allocated memory
    ~TRLMap();
    
    // Non-copyable
    TRLMap(const TRLMap&) = delete;
    TRLMap& operator=(const TRLMap&) = delete;
    
    // Non-movable (because we manage raw pointers)
    TRLMap(TRLMap&&) = delete;
    TRLMap& operator=(TRLMap&&) = delete;
    
    // Get retrieves values from the TRL map for the given key
    // Returns a vector of bucket IDs that match the key
    void Get(const uint8_t* key, size_t keyLen, uint16_t* outValues, size_t* outCount);
    
    // Put inserts or updates a value in the TRL map for the given key
    void Put(const uint8_t* key, size_t keyLen, uint16_t value);
    
    // HandleCompaction updates the TRL map during compaction
    // It zeros out old entries for the given key's old bucket IDs and inserts a new entry
    void HandleCompaction(const uint8_t* key, size_t keyLen,
                         const uint16_t* oldBucketIDs, size_t oldBucketIDCount,
                         uint16_t newBucketID);
    
    // CleanupChunk removes zeroed entries from a chunk and zeros out bitmap positions
    // that have no remaining entries. If the chunk becomes empty, it is deallocated.
    void CleanupChunk(uint64_t chunkIdx);
    
    // Helper functions
    static uint64_t ChunkIndex(uint64_t hash);
    static uint64_t BitOffset(uint64_t hash);
    
private:
    // Global bitmap: tracks which slots have entries (1 bit per slot)
    uint8_t* bitmap_;       // Raw pointer to bitmap
    size_t bitmapSize_;     // Size of bitmap in bytes
    
    // Lock bitmap: one byte per chunk for locking (std::atomic<uint8_t>)
    std::atomic<uint8_t>* lockBitmap_;  // Lock bitmap (1 byte per chunk)
    
    // Global table: array of chunk data (one per 1024-bit region)
    Chunk* chunks_;         // Raw pointer to chunks array
    size_t numChunks_;      // Number of chunks
    
    // Number of bits in the bit-space (smallest power of 2 >= number of keys)
    uint64_t bitSpaceSize_;
    uint64_t bitSpacePower_;
    
    // Number of lookahead bits consumed
    uint64_t lookaheadConsumed_;
    
    // Helper function to compute hash of a key
    uint64_t HashKey(const uint8_t* key, size_t keyLen) const;
    
    // Helper functions for locking/unlocking chunks
    void LockChunk(uint64_t chunkIdx);
    void UnlockChunk(uint64_t chunkIdx);
};

} // namespace axiom

#endif // TRL_MAP_H

