#include <cassert>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <climits>
#include <iomanip>
#include <iostream>
#include <vector>
#include <random>

// Reference implementation: simple bit-by-bit shifting (guaranteed correct)
static void ShiftBitsRight_Reference(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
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

void ShiftBitsRight_Local(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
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
                std::cerr << "ERROR: chunkBits=0 but bitsRemaining=" << bitsRemaining 
                          << " (srcByte=" << currentSrcByte << ", dstByte=" << currentDstByte
                          << ", srcBit=" << currentSrcBit << ", dstBit=" << currentDstBit << ")\n";
                assert(false && "chunkBits became 0 while bitsRemaining > 0");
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

// Helper function to read a bit from a byte array
static inline uint8_t ReadBit(const uint8_t* data, size_t bitOffset) {
    size_t byteIdx = bitOffset / 8;
    size_t bitIdx = bitOffset % 8;
    return (data[byteIdx] >> bitIdx) & 1;
}

// Helper function to set a bit in a byte array
static inline void SetBit(uint8_t* data, size_t bitOffset, uint8_t value) {
    size_t byteIdx = bitOffset / 8;
    size_t bitIdx = bitOffset % 8;
    if (value) {
        data[byteIdx] |= (1 << bitIdx);
    } else {
        data[byteIdx] &= ~(1 << bitIdx);
    }
}

// Helper function to compare bit ranges
static bool CompareBits(const uint8_t* data1, const uint8_t* data2, 
                        size_t bitOffset, size_t numBits) {
    for (size_t i = 0; i < numBits; i++) {
        size_t bitPos = bitOffset + i;
        uint8_t bit1 = ReadBit(data1, bitPos);
        uint8_t bit2 = ReadBit(data2, bitPos);
        if (bit1 != bit2) {
            std::cerr << "Mismatch at bit " << bitPos << ": expected " 
                      << (int)bit2 << ", got " << (int)bit1 << std::endl;
            return false;
        }
    }
    return true;
}

// Helper function to compare entire byte arrays
static bool CompareArrays(const uint8_t* data1, const uint8_t* data2, size_t numBytes) {
    for (size_t i = 0; i < numBytes; i++) {
        if (data1[i] != data2[i]) {
            return false;
        }
    }
    return true;
}

// On failure: print test name, shift params, and full actual vs expected hex dumps (no core dump)
static void DumpShiftFailure(const char* testName,
    size_t srcBitOffset, size_t dstBitOffset, size_t numBits,
    const uint8_t* actual, const uint8_t* expected, size_t numBytes) {
    std::cerr << "\n=== ShiftBitsRight FAILED: " << testName << " ===\n";
    std::cerr << "  srcBitOffset=" << srcBitOffset << " dstBitOffset=" << dstBitOffset
              << " numBits=" << numBits << " numBytes=" << numBytes << "\n\n";
    std::cerr << "  ACTUAL (got):\n";
    for (size_t i = 0; i < numBytes; i += 16) {
        std::cerr << "    ";
        for (size_t j = i; j < i + 16 && j < numBytes; j++) {
            std::cerr << std::hex << std::setw(2) << std::setfill('0') << (int)actual[j] << " ";
        }
        std::cerr << std::dec << "\n";
    }
    std::cerr << "  EXPECTED:\n";
    for (size_t i = 0; i < numBytes; i += 16) {
        std::cerr << "    ";
        for (size_t j = i; j < i + 16 && j < numBytes; j++) {
            std::cerr << std::hex << std::setw(2) << std::setfill('0') << (int)expected[j] << " ";
        }
        std::cerr << std::dec << "\n";
    }
    std::cerr << std::endl;
}

// Parameterized test for entry-sized shifts
// Tests shifting multiple entries of a given size
// If insertPosition is SIZE_MAX, uses a random position
// If entrySize is 0, uses a random entry size between 6 and 24 bits
void TestEntrySizeShift(size_t entrySize, size_t numEntries, size_t insertPosition, uint32_t seed = 42) {
    // Generate random values if requested
    std::mt19937 rng(seed);
    
    // Generate random entry size if requested (0 means random)
    if (entrySize == 0) {
        std::uniform_int_distribution<size_t> sizeDist(6, 24);
        entrySize = sizeDist(rng);
    }
    
    // Generate random position if requested
    if (insertPosition == SIZE_MAX) {
        std::uniform_int_distribution<size_t> posDist(0, numEntries - 1);
        insertPosition = posDist(rng);
    }
    
    // Note: entrySize and insertPosition are now set (either from params or random)
    std::cout << "Test Entry Size " << entrySize << " bits, " << numEntries 
              << " entries, insert at position " << insertPosition << "... ";
    std::cout.flush();
    
    // Allocate enough space: need room for numEntries + 1 entries
    size_t totalBits = (numEntries + 1) * entrySize;
    size_t totalBytes = (totalBits + 7) / 8;
    size_t bufferSize = totalBytes + 64; // Extra padding for safety
    
    // (a) Fill with arbitrary data
    std::vector<uint8_t> data(bufferSize, 0);
    std::vector<uint8_t> expected(bufferSize, 0);
    
    std::uniform_int_distribution<uint8_t> dist(0, 255);
    
    // Fill with random data
    for (size_t i = 0; i < bufferSize; i++) {
        data[i] = dist(rng);
        expected[i] = data[i];
    }
    
    // Calculate shift parameters
    size_t srcBitOffset = insertPosition * entrySize;
    size_t dstBitOffset = (insertPosition + 1) * entrySize;
    size_t numBitsToShift = (numEntries - insertPosition) * entrySize;
    
    // (b) Compute expected result using reference implementation
    ShiftBitsRight_Reference(expected.data(), srcBitOffset, dstBitOffset, numBitsToShift);
    
    // (c) Run optimized implementation and compare
    ShiftBitsRight_Local(data.data(), srcBitOffset, dstBitOffset, numBitsToShift);
    
    // Compare results
    if (!CompareArrays(data.data(), expected.data(), bufferSize)) {
        DumpShiftFailure("TestEntrySizeShift", srcBitOffset, dstBitOffset, numBitsToShift,
                         data.data(), expected.data(), bufferSize);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// ShiftBitsRight_Local is defined at the top of this file

// Test 1: Basic functionality - shift a simple pattern (compare against reference)
void TestBasicShift() {
    std::cout << "Test 1: Basic shift... ";
    
    // Create test data: [11110000] in first byte
    uint8_t data[16] = {0};
    uint8_t expected[16] = {0};
    
    // Set source bits: bits 0-3 = 1111
    for (size_t i = 0; i < 4; i++) {
        SetBit(data, i, 1);
        SetBit(expected, i, 1);
    }
    
    // Expected = reference result (reference only copies, does not clear source)
    ShiftBitsRight_Reference(expected, 0, 10, 4);
    // Shift bits 0-3 to position 10-13 with implementation under test
    ShiftBitsRight_Local(data, 0, 10, 4);
    
    if (memcmp(data, expected, 16) != 0) {
        DumpShiftFailure("TestBasicShift", 0, 10, 4, data, expected, 16);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 2: Edge case - zero bits
void TestZeroBits() {
    std::cout << "Test 2: Zero bits... ";
    uint8_t data[16] = {0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t original[16];
    memcpy(original, data, 16);
    
    ShiftBitsRight_Local(data, 5, 10, 0);
    
    if (memcmp(data, original, 16) != 0) {
        DumpShiftFailure("TestZeroBits", 5, 10, 0, data, original, 16);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 3: Edge case - same offset
void TestSameOffset() {
    std::cout << "Test 3: Same offset... ";
    uint8_t data[16] = {0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t original[16];
    memcpy(original, data, 16);
    
    ShiftBitsRight_Local(data, 10, 10, 20);
    
    if (memcmp(data, original, 16) != 0) {
        DumpShiftFailure("TestSameOffset", 10, 10, 20, data, original, 16);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 4: Small shift (< 64 bits) - tests fallback path
void TestSmallShift() {
    std::cout << "Test 4: Small shift (< 64 bits)... ";
    
    uint8_t data[16] = {0};
    uint8_t expected[16] = {0};
    
    // Set pattern: 10101010 starting at bit 2, 8 bits
    for (size_t i = 0; i < 8; i++) {
        SetBit(data, 2 + i, (i % 2) ? 0 : 1);
        SetBit(expected, 2 + i, (i % 2) ? 0 : 1);
    }
    ShiftBitsRight_Reference(expected, 2, 15, 8);
    ShiftBitsRight_Local(data, 2, 15, 8);
    
    if (!CompareBits(data, expected, 0, 128)) {
        DumpShiftFailure("TestSmallShift", 2, 15, 8, data, expected, 16);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 5: Large shift (>= 64 bits) - tests 64-bit optimization path
void TestLargeShift() {
    std::cout << "Test 5: Large shift (>= 64 bits)... ";
    
    uint8_t data[32] = {0};
    uint8_t expected[32] = {0};
    
    // Set pattern: alternating bits for 80 bits starting at bit 5
    for (size_t i = 0; i < 80; i++) {
        SetBit(data, 5 + i, (i % 2) ? 1 : 0);
        SetBit(expected, 5 + i, (i % 2) ? 1 : 0);
    }
    ShiftBitsRight_Reference(expected, 5, 20, 80);
    ShiftBitsRight_Local(data, 5, 20, 80);
    
    if (!CompareBits(data, expected, 0, 256)) {
        DumpShiftFailure("TestLargeShift", 5, 20, 80, data, expected, 32);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 6: Byte-aligned shift
void TestByteAlignedShift() {
    std::cout << "Test 6: Byte-aligned shift... ";
    
    uint8_t data[16] = {0};
    data[1] = 0xAA;  // 10101010
    
    uint8_t expected[16] = {0};
    expected[1] = 0xAA;
    ShiftBitsRight_Reference(expected, 8, 24, 8);
    ShiftBitsRight_Local(data, 8, 24, 8);  // Shift 1 byte by 2 bytes
    
    if (memcmp(data, expected, 16) != 0) {
        DumpShiftFailure("TestByteAlignedShift", 8, 24, 8, data, expected, 16);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 7: Unaligned shift (bit-level)
void TestUnalignedShift() {
    std::cout << "Test 7: Unaligned shift... ";
    
    uint8_t data[16] = {0};
    uint8_t expected[16] = {0};
    
    // Set 5 bits starting at bit 3: 10101
    SetBit(data, 3, 1);
    SetBit(data, 4, 0);
    SetBit(data, 5, 1);
    SetBit(data, 6, 0);
    SetBit(data, 7, 1);
    SetBit(expected, 3, 1);
    SetBit(expected, 4, 0);
    SetBit(expected, 5, 1);
    SetBit(expected, 6, 0);
    SetBit(expected, 7, 1);
    ShiftBitsRight_Reference(expected, 3, 11, 5);
    ShiftBitsRight_Local(data, 3, 11, 5);
    
    if (!CompareBits(data, expected, 0, 128)) {
        DumpShiftFailure("TestUnalignedShift", 3, 11, 5, data, expected, 16);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 8: Boundary case - shift near array end
void TestBoundaryShift() {
    std::cout << "Test 8: Boundary shift... ";
    
    uint8_t data[4] = {0};
    uint8_t expected[4] = {0};
    
    // Set bits 20-23 (near end of 32-bit array)
    for (size_t i = 0; i < 4; i++) {
        SetBit(data, 20 + i, 1);
        SetBit(expected, 20 + i, 1);
    }
    ShiftBitsRight_Reference(expected, 20, 24, 4);
    ShiftBitsRight_Local(data, 20, 24, 4);
    
    if (!CompareBits(data, expected, 0, 32)) {
        DumpShiftFailure("TestBoundaryShift", 20, 24, 4, data, expected, 4);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 9: Real-world scenario - shift entry-sized chunks (10 bits)
void TestEntrySizedShift() {
    std::cout << "Test 9: Entry-sized shift (10 bits)... ";
    
    uint8_t data[64] = {0};
    uint8_t expected[64] = {0};
    
    // Simulate 5 entries of 10 bits each
    for (size_t entry = 0; entry < 5; entry++) {
        size_t entryStart = entry * 10;
        // Pattern: continuation(1) + data(8) + consumed(1)
        SetBit(data, entryStart, 1);
        for (size_t i = 1; i < 9; i++) {
            SetBit(data, entryStart + i, (entry + i) % 2);
        }
        SetBit(data, entryStart + 9, 0);
        SetBit(expected, entryStart, 1);
        for (size_t i = 1; i < 9; i++) {
            SetBit(expected, entryStart + i, (entry + i) % 2);
        }
        SetBit(expected, entryStart + 9, 0);
    }
    ShiftBitsRight_Reference(expected, 0, 10, 50);
    ShiftBitsRight_Local(data, 0, 10, 50);
    
    if (!CompareBits(data, expected, 0, 512)) {
        DumpShiftFailure("TestEntrySizedShift", 0, 10, 50, data, expected, 64);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

// Test 10: Multiple iterations (large shift requiring multiple 64-bit chunks)
void TestMultipleIterations() {
    std::cout << "Test 10: Multiple iterations (200 bits)... ";
    
    uint8_t data[64] = {0};
    uint8_t expected[64] = {0};
    
    // Set pattern for 200 bits
    for (size_t i = 0; i < 200; i++) {
        SetBit(data, 5 + i, (i % 3 == 0) ? 1 : 0);
        SetBit(expected, 5 + i, (i % 3 == 0) ? 1 : 0);
    }
    ShiftBitsRight_Reference(expected, 5, 30, 200);
    ShiftBitsRight_Local(data, 5, 30, 200);
    
    if (!CompareBits(data, expected, 0, 512)) {
        DumpShiftFailure("TestMultipleIterations", 5, 30, 200, data, expected, 64);
        std::cerr << "FAILED\n";
        std::exit(1);
    }
    std::cout << "PASSED\n";
}

void RunShiftBitsTests() {
    std::cout << "Testing ShiftBitsRight function...\n\n";
    
    // Basic functionality tests
    TestBasicShift();
    TestZeroBits();
    TestSameOffset();
    TestSmallShift();
    TestLargeShift();
    TestByteAlignedShift();
    TestUnalignedShift();
    TestBoundaryShift();
    TestEntrySizedShift();
    TestMultipleIterations();
    
    // Parameterized entry size tests
    std::cout << "\n--- Entry Size Tests (using reference implementation) ---\n";
    
    // Test 16-bit entries (small entries: 1 + 8 + 6 + 1)
    TestEntrySizeShift(16, 10, 0);   // Insert at start
    TestEntrySizeShift(16, 10, 5);   // Insert in middle
    TestEntrySizeShift(16, 10, 9);   // Insert near end
    TestEntrySizeShift(16, 100, 0);  // Many entries, insert at start
    TestEntrySizeShift(16, 100, 50); // Many entries, insert in middle
    TestEntrySizeShift(16, 500, 0);  // Large number of entries
    
    // Test 24-bit entries (large entries: 1 + 8 + 14 + 1)
    TestEntrySizeShift(24, 10, 0);
    TestEntrySizeShift(24, 10, 5);
    TestEntrySizeShift(24, 100, 0);
    TestEntrySizeShift(24, 100, 50);
    TestEntrySizeShift(24, 500, 0);
    
    // Test 10-bit entries (hypothetical smaller entry size)
    TestEntrySizeShift(10, 10, 0);
    TestEntrySizeShift(10, 10, 5);
    TestEntrySizeShift(10, 100, 0);
    TestEntrySizeShift(10, 500, 0);
    
    // Test edge cases with different entry sizes
    TestEntrySizeShift(8, 20, 10);   // Byte-aligned
    TestEntrySizeShift(12, 20, 10);  // Non-byte-aligned
    TestEntrySizeShift(20, 20, 10);  // Another non-byte-aligned
    
    // Randomized position tests
    std::cout << "\n--- Randomized Position Tests ---\n";
    for (uint32_t seed = 1; seed <= 20; seed++) {
        TestEntrySizeShift(16, 50, SIZE_MAX, seed);   // Random position, 16-bit entries
    }
    for (uint32_t seed = 1; seed <= 20; seed++) {
        TestEntrySizeShift(24, 50, SIZE_MAX, seed);   // Random position, 24-bit entries
    }
    for (uint32_t seed = 1; seed <= 20; seed++) {
        TestEntrySizeShift(10, 50, SIZE_MAX, seed);   // Random position, 10-bit entries
    }
    // Test with larger entry counts and random positions
    for (uint32_t seed = 1; seed <= 10; seed++) {
        TestEntrySizeShift(16, 200, SIZE_MAX, seed);  // Random position, 200 entries
    }
    for (uint32_t seed = 1; seed <= 10; seed++) {
        TestEntrySizeShift(24, 200, SIZE_MAX, seed);  // Random position, 200 entries
    }
    for (uint32_t seed = 1; seed <= 5; seed++) {
        TestEntrySizeShift(16, 500, SIZE_MAX, seed);  // Random position, 500 entries
    }
    for (uint32_t seed = 1; seed <= 5; seed++) {
        TestEntrySizeShift(24, 500, SIZE_MAX, seed);  // Random position, 500 entries
    }
    
    // Randomized entry size tests - more comprehensive
    std::cout << "\n--- Randomized Entry Size Tests (6-24 bits) ---\n";
    for (uint32_t seed = 100; seed <= 149; seed++) {
        TestEntrySizeShift(0, 50, SIZE_MAX, seed);   // Random entry size, random position, 50 entries
    }
    for (uint32_t seed = 100; seed <= 149; seed++) {
        TestEntrySizeShift(0, 100, SIZE_MAX, seed);  // Random entry size, random position, 100 entries
    }
    for (uint32_t seed = 100; seed <= 124; seed++) {
        TestEntrySizeShift(0, 200, SIZE_MAX, seed);  // Random entry size, random position, 200 entries
    }
    for (uint32_t seed = 100; seed <= 124; seed++) {
        TestEntrySizeShift(0, 500, SIZE_MAX, seed);  // Random entry size, random position, 500 entries
    }
    // Test edge cases with small entry sizes and many entries
    for (uint32_t seed = 200; seed <= 249; seed++) {
        TestEntrySizeShift(0, 300, SIZE_MAX, seed);  // More entries, random sizes
    }
    // Test with very small entry sizes (6-8 bits) and many entries
    for (uint32_t seed = 300; seed <= 349; seed++) {
        std::mt19937 rng(seed);
        std::uniform_int_distribution<size_t> sizeDist(6, 8);
        size_t entrySize = sizeDist(rng);
        std::uniform_int_distribution<size_t> posDist(0, 299);
        size_t pos = posDist(rng);
        TestEntrySizeShift(entrySize, 300, pos, seed);
    }
    
    std::cout << "\nAll tests completed successfully!\n";
}
