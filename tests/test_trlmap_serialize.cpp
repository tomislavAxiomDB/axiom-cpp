#include "test_trlmap_serialize.h"
#include "trl_map.h"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <vector>
#include <string>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>

#include <zstd.h>

namespace axiom {

void RunTRLMapSerializeTests(std::optional<uint64_t> seed) {
    constexpr uint64_t kBitSpaceSize = kTrlSlotsPerChunk;  // single chunk
    constexpr uint8_t kLookaheadBits = 8;
    constexpr uint8_t kValueBits = 16;
    constexpr size_t kNumKVs = 100;

    TRLMap map1(kBitSpaceSize, kLookaheadBits, kValueBits);
    TRLMap map2(kBitSpaceSize, kLookaheadBits, kValueBits);

    struct KV {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KV> kvs;
    kvs.reserve(kNumKVs);
    std::mt19937 rng(static_cast<std::mt19937::result_type>(seed.value_or(12345)));
    std::uniform_int_distribution<size_t> keyLenDist(24, 40);
    std::uniform_int_distribution<int> byteDist(0, 255);
    std::uniform_int_distribution<uint32_t> valueDist(0, 65535);
    for (size_t i = 0; i < kNumKVs; i++) {
        KV kv;
        kv.key.resize(keyLenDist(rng));
        for (uint8_t& b : kv.key) b = static_cast<uint8_t>(byteDist(rng));
        kv.value = static_cast<uint16_t>(valueDist(rng));
        kvs.push_back(std::move(kv));
    }

    for (const auto& kv : kvs) {
        map1.Put(kv.key.data(), kv.key.size(), kv.value);
    }

    // Query-FPR cardinality is DISTINCT hashes, not physical version-routes.
    // Add a second route for every key and prove that the sketch (and therefore
    // K) does not double. At U=100,p=5%, the conservative contract is K=11;
    // incorrectly sizing from 200 physical routes would select K=12.
    const uint64_t distinct_once = map1.GetDistinctHashEstimate();
    for (const auto& kv : kvs) {
        map1.Put(kv.key.data(), kv.key.size(), static_cast<uint16_t>(kv.value ^ 1u));
    }
    const uint64_t distinct_twice = map1.GetDistinctHashEstimate();
    if (distinct_once < 90 || distinct_once > 110 ||
        distinct_twice != distinct_once) {
        std::cerr << "Distinct-hash estimate failed: once=" << distinct_once
                  << " twice=" << distinct_twice << std::endl;
        std::exit(1);
    }
    map1.StartLevelLoadWorkers(0.0, std::chrono::milliseconds(1000), 0.0,
                               0.785, 0.05);
    const uint32_t query_k = map1.ContractKeffForLevel(0, 200, {}, false);
    map1.StopLevelLoadWorkers();
    if (query_k != 11) {
        std::cerr << "Distinct-hash query-FPR contract expected K=11, got "
                  << query_k << std::endl;
        std::exit(1);
    }

    // Sanity: Get from map1 before serialize must return our values
    for (size_t i = 0; i < kvs.size(); i++) {
        const KV& kv = kvs[i];
        std::vector<uint16_t> pre = map1.Get(kv.key.data(), kv.key.size());
        bool found = false;
        for (uint16_t v : pre) { if (v == kv.value) { found = true; break; } }
        if (!found) {
            std::cerr << "Pre-serialize: kv[" << i << "] expected " << kv.value
                      << ", got " << pre.size() << " value(s)" << std::endl;
            std::exit(1);
        }
    }

    // Serialize chunk 0 from map1
    size_t sz = map1.GetSerializedChunkSize(0);
    if (sz == 0) {
        std::cerr << "GetSerializedChunkSize(0) returned 0" << std::endl;
        std::exit(1);
    }
    std::vector<uint8_t> buf(sz);
    size_t written = map1.SerializeChunk(0, buf.data(), buf.size());
    if (written != sz) {
        std::cerr << "SerializeChunk: expected " << sz << " bytes, got " << written << std::endl;
        std::exit(1);
    }
    constexpr size_t kHeader = 13;
    constexpr size_t kBitmapBytes = kTrlChunkBitmapBytes;
    size_t bitmap_sum = 0;
    for (size_t i = 0; i < kBitmapBytes && kHeader + i < written; i++)
        bitmap_sum += buf[kHeader + i];
    if (bitmap_sum == 0) {
        std::cerr << "Serialized chunk bitmap section is all zeros (expected some bits set)" << std::endl;
        std::exit(1);
    }

    // Deserialize into map2 (created empty), then fetch from map2
    if (!map2.DeserializeChunk(0, buf.data(), buf.size())) {
        std::cerr << "DeserializeChunk(0, ...) failed" << std::endl;
        std::exit(1);
    }

    for (size_t i = 0; i < kvs.size(); i++) {
        const KV& kv = kvs[i];
        std::vector<uint16_t> values = map2.Get(kv.key.data(), kv.key.size());
        bool found = false;
        for (uint16_t v : values) {
            if (v == kv.value) {
                found = true;
                break;
            }
        }
        if (!found) {
            std::cerr << "After deserialize: kv[" << i << "] (keyLen=" << kv.key.size()
                      << ") expected value " << kv.value << ", got " << values.size() << " value(s)";
            for (size_t j = 0; j < values.size(); ++j) {
                std::cerr << (j ? "," : " [") << " " << values[j];
            }
            if (!values.empty()) std::cerr << " ]";
            std::cerr << std::endl;
            std::exit(1);
        }
    }

    std::cout << "TRLMap serialize/deserialize test passed (" << kvs.size() << " keys)" << std::endl;
}

void RunTRLMapSerializeTwoChunkTests(std::optional<uint64_t> seed) {
    constexpr uint64_t kBitSpaceSize = 2048;  // 2 chunks
    constexpr uint8_t kLookaheadBits = 8;
    constexpr uint8_t kValueBits = 16;
    constexpr size_t kNumKVs = 100;

    TRLMap map1(kBitSpaceSize, kLookaheadBits, kValueBits);
    TRLMap map2(kBitSpaceSize, kLookaheadBits, kValueBits);

    struct KV {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KV> kvs;
    kvs.reserve(kNumKVs);
    std::mt19937 rng(static_cast<std::mt19937::result_type>(seed.value_or(67890)));
    std::uniform_int_distribution<size_t> keyLenDist(1, 32);
    std::uniform_int_distribution<int> byteDist(0, 255);
    std::uniform_int_distribution<uint32_t> valueDist(0, 65535);
    for (size_t i = 0; i < kNumKVs; i++) {
        KV kv;
        kv.key.resize(keyLenDist(rng));
        for (uint8_t& b : kv.key) b = static_cast<uint8_t>(byteDist(rng));
        kv.value = static_cast<uint16_t>(valueDist(rng));
        kvs.push_back(std::move(kv));
    }

    for (const auto& kv : kvs) {
        map1.Put(kv.key.data(), kv.key.size(), kv.value);
    }

    for (size_t i = 0; i < kvs.size(); i++) {
        const KV& kv = kvs[i];
        std::vector<uint16_t> pre = map1.Get(kv.key.data(), kv.key.size());
        bool found = false;
        for (uint16_t v : pre) { if (v == kv.value) { found = true; break; } }
        if (!found) {
            std::cerr << "TwoChunk pre-serialize: kv[" << i << "] expected " << kv.value
                      << ", got " << pre.size() << " value(s)" << std::endl;
            std::exit(1);
        }
    }

    size_t sz0 = map1.GetSerializedChunkSize(0);
    size_t sz1 = map1.GetSerializedChunkSize(1);
    if (sz0 == 0 || sz1 == 0) {
        std::cerr << "GetSerializedChunkSize returned 0 for chunk 0 or 1" << std::endl;
        std::exit(1);
    }
    std::vector<uint8_t> buf(sz0 + sz1);
    size_t written0 = map1.SerializeChunk(0, buf.data(), sz0);
    size_t written1 = map1.SerializeChunk(1, buf.data() + sz0, sz1);
    if (written0 != sz0 || written1 != sz1) {
        std::cerr << "SerializeChunk: got " << written0 << "," << written1 << " expected " << sz0 << "," << sz1 << std::endl;
        std::exit(1);
    }

    if (!map2.DeserializeChunk(0, buf.data(), sz0)) {
        std::cerr << "DeserializeChunk(0, ...) failed" << std::endl;
        std::exit(1);
    }
    if (!map2.DeserializeChunk(1, buf.data() + sz0, sz1)) {
        std::cerr << "DeserializeChunk(1, ...) failed" << std::endl;
        std::exit(1);
    }

    for (size_t i = 0; i < kvs.size(); i++) {
        const KV& kv = kvs[i];
        std::vector<uint16_t> values = map2.Get(kv.key.data(), kv.key.size());
        bool found = false;
        for (uint16_t v : values) {
            if (v == kv.value) {
                found = true;
                break;
            }
        }
        if (!found) {
            std::cerr << "TwoChunk after deserialize: kv[" << i << "] (keyLen=" << kv.key.size()
                      << ") expected value " << kv.value << ", got " << values.size() << " value(s)";
            for (size_t j = 0; j < values.size(); ++j) {
                std::cerr << (j ? "," : " [") << " " << values[j];
            }
            if (!values.empty()) std::cerr << " ]";
            std::cerr << std::endl;
            std::exit(1);
        }
    }

    std::cout << "TRLMap two-chunk serialize/deserialize test passed (" << kvs.size() << " keys)" << std::endl;
}

void RunTRLMapContinuationStatsTests(std::optional<uint64_t> seed,
                                      std::optional<int> bit_space_power,
                                      std::optional<size_t> num_elements,
                                      std::optional<int> lookahead_bits,
                                      std::optional<int> value_bits) {
    const int bsp = bit_space_power.value_or(16);
    if (bsp < 10 || bsp > 63) {
        std::cerr << "Invalid bit_space_power for continuation stats: " << bsp << std::endl;
        std::exit(1);
    }

    const uint64_t kBitSpaceSize = 1ULL << bsp;
    const uint8_t kLookaheadBits = static_cast<uint8_t>(lookahead_bits.value_or(3));

    int vb = value_bits.value_or(6);
    if (vb < 1) vb = 1;
    if (vb > 16) vb = 16;  // TRLMap values are uint16_t
    const uint8_t kValueBits = static_cast<uint8_t>(vb);

    uint16_t kMaxValue = (kValueBits >= 16) ? 65535
                                              : static_cast<uint16_t>((1U << kValueBits) - 1U);
    if (kMaxValue < 1) kMaxValue = 1;

    const size_t kNumKVs = num_elements.value_or(static_cast<size_t>(kBitSpaceSize / 10));

    TRLMap map(kBitSpaceSize, kLookaheadBits, kValueBits);

    std::mt19937 rng(static_cast<std::mt19937::result_type>(seed.value_or(1337)));
    std::uniform_int_distribution<size_t> keyLenDist(24, 40);
    std::uniform_int_distribution<int> byteDist(0, 255);
    std::uniform_int_distribution<uint16_t> valueDist(1, kMaxValue);  // avoid value=0 (skipped on insert)

    struct KV {
        std::vector<uint8_t> key;
        uint16_t value;
    };

    std::vector<KV> kvs;
    kvs.reserve(kNumKVs);
    for (size_t i = 0; i < kNumKVs; i++) {
        KV kv;
        kv.key.resize(keyLenDist(rng));
        for (uint8_t& b : kv.key) b = static_cast<uint8_t>(byteDist(rng));
        kv.value = static_cast<uint16_t>(valueDist(rng));
        kvs.push_back(std::move(kv));
    }

    for (const auto& kv : kvs) {
        map.Put(kv.key.data(), kv.key.size(), kv.value);
    }

    auto allStats = map.GetAllChunksContinuationStats();
    uint64_t totalEntries = 0;
    uint64_t totalNonEmptySlots = 0;
    uint64_t totalContinuationOnes = 0;
    constexpr double kSlotsPerChunk = static_cast<double>(kTrlSlotsPerChunk);
    const size_t numChunks = allStats.size();
    uint64_t chunksWithAnyBitmapBits = 0;
    double sumFillAllChunks = 0.0;
    double sumFillNonEmptyChunks = 0.0;
    double minFillNonEmptyChunks = 1e9;
    double maxFillNonEmptyChunks = 0.0;

    auto gamma_bits_u64 = [](uint64_t x) -> uint64_t {
        // Elias-Gamma code length for x >= 1.
        // If l = floor(log2(x)) + 1, then gamma length = 2*l - 1.
        if (x <= 1) return 1; // x==1 => l=1 => 1 bit ("1")
        const uint64_t l = 64U - static_cast<uint64_t>(__builtin_clzll(x));
        return 2ULL * l - 1ULL;
    };

    auto compressPositionsGammaBits = [&](const std::vector<uint32_t>& positions) -> uint64_t {
        // Encode the sorted list of positions using:
        //  - gamma(k+1), where k = positions.size() (so k=0 maps to gamma(1))
        //  - first gap  = positions[0] + 1 (since base prev=-1)
        //  - subsequent gaps = positions[i] - positions[i-1]  (all >= 1)
        uint64_t bits = gamma_bits_u64(static_cast<uint64_t>(positions.size()) + 1ULL);
        int prev = -1;
        for (uint32_t p : positions) {
            const uint64_t gap = static_cast<uint64_t>(static_cast<int64_t>(p) - prev);
            prev = static_cast<int>(p);
            bits += gamma_bits_u64(gap);
        }
        return bits;
    };

    auto compressPositionsRiceBestBits = [&](const std::vector<uint32_t>& positions) -> uint64_t {
        // Similar structure to gamma positions, but gaps are Golomb-Rice coded.
        // We encode:
        //   count = gamma(k+1)
        //   gaps = firstGap=pos0+1 and subsequent gaps = pos[i]-pos[i-1] (all >= 1)
        //   encode n = gap-1 (>=0) with Rice(kRice): unary(q) + kRice-bit remainder.
        //
        // Predicted bit length; no actual bytestream emitted.
        const uint64_t count = static_cast<uint64_t>(positions.size());
        const uint64_t countBits = gamma_bits_u64(count + 1ULL);

        if (count == 0) {
            return countBits; // no gaps
        }

        // Compute gaps once.
        std::vector<uint64_t> gaps;
        gaps.reserve(positions.size());
        int prev = -1;
        for (uint32_t p : positions) {
            const uint64_t gap = static_cast<uint64_t>(static_cast<int64_t>(p) - prev);
            prev = static_cast<int>(p);
            gaps.push_back(gap);
        }

        // Try small range of Rice parameters. Higher k means larger remainders.
        // This is brute-force on this test sample only.
        uint64_t bestBits = UINT64_MAX;
        for (uint32_t kRice = 0; kRice <= 12; kRice++) {
            uint64_t gapBits = 0;
            for (uint64_t gap : gaps) {
                const uint64_t n = gap - 1ULL; // n >= 0
                const uint64_t q = (kRice == 0) ? n : (n >> kRice);
                // Unary(q): q zeros + 1
                // Remainder: kRice bits (always written even if kRice==0 => 0 bits)
                gapBits += q + 1ULL + static_cast<uint64_t>(kRice);
            }
            const uint64_t totalBits = countBits + gapBits;
            if (totalBits < bestBits) bestBits = totalBits;
        }
        return bestBits;
    };

    uint64_t baselineBits = 0; // 1 bit/entry (current continuation storage)
    uint64_t contZerosAlwaysBits = 0; // gamma-encode positions where cont=0 (always)
    uint64_t contMinorityBits = 0;    // gamma-encode minority bit positions + 1 flag bit/chunk
    uint64_t contMinorityFlagBits = 0;
    uint64_t contZerosAlwaysRiceBits = 0; // best Rice gaps for cont=0 positions
    uint64_t contMinorityRiceBits = 0;     // best Rice gaps + 1 flag bit/chunk

    auto RoundUpTo4U32 = [](uint32_t x) -> uint32_t { return (x + 3U) & ~3U; };
    auto CalculateAllocationSizeLocal = [&](uint32_t elementCount, uint32_t bitsPerEntry) -> size_t {
        uint32_t cap = RoundUpTo4U32(elementCount);
        return (static_cast<size_t>(cap) * static_cast<size_t>(bitsPerEntry) + 7) / 8;
    };

    for (size_t ci = 0; ci < allStats.size(); ci++) {
        const auto& st = allStats[ci];
        const double fill = static_cast<double>(st.nonEmptySlots) / kSlotsPerChunk;
        sumFillAllChunks += fill;
        if (st.nonEmptySlots > 0) {
            chunksWithAnyBitmapBits++;
            sumFillNonEmptyChunks += fill;
            minFillNonEmptyChunks = std::min(minFillNonEmptyChunks, fill);
            maxFillNonEmptyChunks = std::max(maxFillNonEmptyChunks, fill);
        }

        if (st.entryCount != st.continuationOnes + st.continuationZeros) {
            std::cerr << "Continuation accounting mismatch at chunk " << st.chunkIdx
                      << ": entryCount=" << st.entryCount
                      << " ones=" << st.continuationOnes
                      << " zeros=" << st.continuationZeros << std::endl;
            std::exit(1);
        }
        if (st.continuationOnes != st.nonEmptySlots) {
            std::cerr << "Continuation ones != nonEmptySlots at chunk " << st.chunkIdx
                      << ": ones=" << st.continuationOnes
                      << " nonEmptySlots=" << st.nonEmptySlots
                      << " entryCount=" << st.entryCount << std::endl;
            std::exit(1);
        }

        totalEntries += st.entryCount;
        totalNonEmptySlots += st.nonEmptySlots;
        totalContinuationOnes += st.continuationOnes;

        baselineBits += st.entryCount;

        // Compressor experiments: extract positions and compute theoretical bit lengths.
        if (st.entryCount > 0) {
            // Compress positions of cont=0 (always).
            std::vector<uint32_t> posZeros = map.GetChunkContinuationPositions(st.chunkIdx, false /*contIsOne*/);
            if (posZeros.size() != static_cast<size_t>(st.continuationZeros)) {
                std::cerr << "Positions(cont=0) mismatch at chunk " << st.chunkIdx << std::endl;
                std::exit(1);
            }
            contZerosAlwaysBits += compressPositionsGammaBits(posZeros);
            contZerosAlwaysRiceBits += compressPositionsRiceBestBits(posZeros);

            // Minority encoding: if zeros are minority/equal, store zeros positions; else store ones positions.
            const bool zerosAreMinorityOrEqual = (st.continuationZeros <= st.continuationOnes);
            std::vector<uint32_t> posMinor = zerosAreMinorityOrEqual
                ? std::move(posZeros)
                : map.GetChunkContinuationPositions(st.chunkIdx, true /*contIsOne*/);

            const uint64_t minorityPosBits = compressPositionsGammaBits(posMinor);
            const uint64_t minorityPosRiceBits = compressPositionsRiceBestBits(posMinor);
            contMinorityFlagBits += 1; // flag to indicate whether positions refer to cont=0 or cont=1
            contMinorityBits += 1 + minorityPosBits; // 1 flag bit + encoded positions
            contMinorityRiceBits += 1 + minorityPosRiceBits;

            // When we moved posZeros into posMinor, ensure we don't use posZeros further.
        }
    }

    if (totalEntries == 0) {
        std::cerr << "No entries inserted; cannot test continuation stats." << std::endl;
        std::exit(1);
    }
    if (totalNonEmptySlots == 0) {
        std::cerr << "No non-empty slots despite having entries." << std::endl;
        std::exit(1);
    }
    if (totalContinuationOnes != totalNonEmptySlots) {
        std::cerr << "Global mismatch: totalContinuationOnes=" << totalContinuationOnes
                  << " totalNonEmptySlots=" << totalNonEmptySlots << std::endl;
        std::exit(1);
    }

    const double p1 = static_cast<double>(totalContinuationOnes) / static_cast<double>(totalEntries);
    const double avgEntriesPerNonEmptySlot =
        static_cast<double>(totalEntries) / static_cast<double>(totalNonEmptySlots);
    std::cout << "TRLMap continuation stats test passed" << std::endl;
    std::cout << "  bitSpaceSize=" << kBitSpaceSize
              << " lookaheadBits=" << static_cast<int>(kLookaheadBits)
              << " valueBits=" << static_cast<int>(kValueBits)
              << " numKVs=" << kNumKVs << std::endl;
    std::cout << "  totalEntries=" << totalEntries
              << " nonEmptySlots=" << totalNonEmptySlots
              << " p1(cont=1)=" << p1
              << " avgEntriesPerNonEmptySlot=" << avgEntriesPerNonEmptySlot
              << std::endl;

    const double avgFillAllChunks = (numChunks > 0) ? (sumFillAllChunks / static_cast<double>(numChunks)) : 0.0;
    const double avgFillNonEmptyChunks =
        (chunksWithAnyBitmapBits > 0) ? (sumFillNonEmptyChunks / static_cast<double>(chunksWithAnyBitmapBits)) : 0.0;

    std::cout << "  bitmapFillRatio: avgAllChunks=" << avgFillAllChunks
              << " avgNonEmptyChunks=" << avgFillNonEmptyChunks
              << " nonEmptyChunkCount=" << chunksWithAnyBitmapBits
              << "/" << numChunks
              << " minNonEmpty=" << (minFillNonEmptyChunks < 1e8 ? minFillNonEmptyChunks : 0.0)
              << " maxNonEmpty=" << maxFillNonEmptyChunks
              << std::endl;

    const double baselineBPE = (totalEntries > 0) ? static_cast<double>(baselineBits) / static_cast<double>(totalEntries) : 0.0;
    const double zerosAlwaysBPE = (totalEntries > 0) ? static_cast<double>(contZerosAlwaysBits) / static_cast<double>(totalEntries) : 0.0;
    const double minorityBPE = (totalEntries > 0) ? static_cast<double>(contMinorityBits) / static_cast<double>(totalEntries) : 0.0;

    std::cout << "  continuationBit compressors (theoretical):" << std::endl;
    std::cout << "    baseline (raw cont=1 bit/entry): bits=" << baselineBits
              << " bpe=" << baselineBPE << std::endl;
    std::cout << "    zeros-positions gamma (cont=0 positions): bits=" << contZerosAlwaysBits
              << " bpe=" << zerosAlwaysBPE << std::endl;

    const double zerosAlwaysRiceBPE =
        (totalEntries > 0) ? static_cast<double>(contZerosAlwaysRiceBits) / static_cast<double>(totalEntries) : 0.0;
    const double minorityRiceBPE =
        (totalEntries > 0) ? static_cast<double>(contMinorityRiceBits) / static_cast<double>(totalEntries) : 0.0;

    std::cout << "    zeros-positions Rice(best k): bits=" << contZerosAlwaysRiceBits
              << " bpe=" << zerosAlwaysRiceBPE << std::endl;
    std::cout << "    minority-positions gamma + 1 flag/chunk: bits=" << contMinorityBits
              << " bpe=" << minorityBPE << std::endl;
    std::cout << "    minority-positions Rice(best k) + 1 flag/chunk: bits=" << contMinorityRiceBits
              << " bpe=" << minorityRiceBPE << std::endl;

    // Baseline: compress the packed chunk payload bytes (entries only; no bitmap)
    // with Zstd, to estimate remaining compressible structure.
    const uint32_t bitsPerEntry = 2u + static_cast<uint32_t>(kLookaheadBits) + static_cast<uint32_t>(kValueBits);
    constexpr size_t kChunkHeaderSize = 13;     // [chunkIdx:8 LE][bitsPerEntry:1][ec:4 LE]
    constexpr size_t kChunkBitmapBytes = kTrlChunkBitmapBytes;
    constexpr size_t kPayloadOffset = kChunkHeaderSize + kChunkBitmapBytes;

    const int zstdLevel = 3;
    size_t totalPayloadRawBytes = 0;
    size_t totalPayloadCompressedBytes = 0;

    for (uint64_t ci = 0; ci < numChunks; ci++) {
        const auto& st = allStats[ci];
        if (st.entryCount == 0) continue;

        const size_t entryBytes = CalculateAllocationSizeLocal(st.entryCount, bitsPerEntry);
        if (entryBytes == 0) continue;

        const size_t serSz = map.GetSerializedChunkSize(ci);
        if (serSz == 0) continue;

        std::vector<uint8_t> buf(serSz);
        size_t written = map.SerializeChunk(ci, buf.data(), buf.size());
        if (written != serSz) {
            std::cerr << "SerializeChunk failed for chunk " << ci << std::endl;
            std::exit(1);
        }

        if (kPayloadOffset + entryBytes > serSz) {
            std::cerr << "Payload slicing out of bounds for chunk " << ci << std::endl;
            std::exit(1);
        }

        const void* src = buf.data() + kPayloadOffset;
        const size_t srcSize = entryBytes;
        totalPayloadRawBytes += srcSize;

        const size_t maxDst = ZSTD_compressBound(srcSize);
        std::vector<uint8_t> dst(maxDst);
        const size_t cSize = ZSTD_compress(dst.data(), maxDst, src, srcSize, zstdLevel);
        if (ZSTD_isError(cSize)) {
            std::cerr << "ZSTD_compress error for chunk " << ci << ": " << ZSTD_getErrorName(cSize) << std::endl;
            std::exit(1);
        }
        totalPayloadCompressedBytes += cSize;
    }

    if (totalPayloadRawBytes > 0) {
        const double rawB = static_cast<double>(totalPayloadRawBytes);
        const double cB = static_cast<double>(totalPayloadCompressedBytes);
        const double byteRatio = cB / rawB;
        const double bpeRaw = (rawB * 8.0) / static_cast<double>(totalEntries);
        const double bpeC = (cB * 8.0) / static_cast<double>(totalEntries);
        std::cout << "  zstd payload compression baseline (entries only, no bitmap):" << std::endl;
        std::cout << "    zstdLevel=" << zstdLevel
                  << " rawPayloadBytes=" << totalPayloadRawBytes
                  << " compressedPayloadBytes=" << totalPayloadCompressedBytes
                  << " byteRatio=" << byteRatio
                  << std::endl;
        std::cout << "    bpeRaw=" << bpeRaw << " bpeCompressed=" << bpeC << std::endl;
    }
}

void RunTRLMapReplayTests(std::optional<uint64_t> seed,
                          std::optional<int> bit_space_power,
                          std::optional<size_t> num_elements,
                          std::optional<int> lookahead_bits,
                          bool nocleanup) {
    try {
    const int bsp = bit_space_power.value_or(16);
    const uint64_t kBitSpaceSize = 1ULL << bsp;
    const uint8_t kLookaheadBits = static_cast<uint8_t>(lookahead_bits.value_or(3));
    const uint16_t kMaxValue = 63;
    uint8_t kValueBits = 0;
    { uint16_t t = kMaxValue; while (t > 0) { kValueBits++; t >>= 1; } }
    if (kValueBits == 0) kValueBits = 1;
    const size_t kNumKVs = num_elements.value_or(kBitSpaceSize / 10);

    std::string tmpDir = "/tmp/trlmap_replay_test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    struct KV {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KV> kvs;
    kvs.reserve(kNumKVs);
    std::mt19937 rng(static_cast<std::mt19937::result_type>(seed.value_or(99999)));
    std::uniform_int_distribution<size_t> keyLenDist(24, 40);
    std::uniform_int_distribution<int> byteDist(0, 255);
    std::uniform_int_distribution<uint16_t> valueDist(1, kMaxValue);
    for (size_t i = 0; i < kNumKVs; i++) {
        KV kv;
        kv.key.resize(keyLenDist(rng));
        for (uint8_t& b : kv.key) b = static_cast<uint8_t>(byteDist(rng));
        kv.value = static_cast<uint16_t>(valueDist(rng));
        kvs.push_back(std::move(kv));
    }

    // Phase 1: Put all keys with checkpoint worker, destroy map (flushes L0).
    {
        TRLMap map1(kBitSpaceSize, kLookaheadBits, kValueBits, 1, tmpDir, true);
        size_t warmupCount = kNumKVs / 2;
        size_t timedCount = kNumKVs - warmupCount;
        std::cout << "Warmup insertions: " << warmupCount << " (untimed)" << std::endl;
        std::cout << "Timed insertions:  " << timedCount << std::endl;
        for (size_t i = 0; i < warmupCount; i++) {
            map1.Put(kvs[i].key.data(), kvs[i].key.size(), kvs[i].value);
        }
        auto insertStart = std::chrono::high_resolution_clock::now();
        for (size_t i = warmupCount; i < kNumKVs; i++) {
            map1.Put(kvs[i].key.data(), kvs[i].key.size(), kvs[i].value);
        }
        auto insertEnd = std::chrono::high_resolution_clock::now();
        auto insertElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(insertEnd - insertStart);
        std::cout << "Put phase time: " << insertElapsed.count() << " ns ("
                  << insertElapsed.count() / 1000000.0 << " ms)" << std::endl;
        std::cout << "Average time per Put (timed): "
                  << (insertElapsed.count() / static_cast<double>(timedCount)) << " ns" << std::endl;
    }

    // Phase 2: Create new map (constructor replays from disk), verify all keys.
    {
        TRLMap map2(kBitSpaceSize, kLookaheadBits, kValueBits, 1, tmpDir);
        size_t post_passed = 0, post_failed = 0, post_total_returned = 0;
        for (size_t i = 0; i < kvs.size(); i++) {
            const KV& kv = kvs[i];
            auto vals = map2.Get(kv.key.data(), kv.key.size());
            post_total_returned += vals.size();
            bool found = false;
            for (uint16_t v : vals) { if (v == kv.value) { found = true; break; } }
            if (found) {
                post_passed++;
            } else {
                post_failed++;
                std::cerr << "Replay post-recovery: kv[" << i << "] (keyLen=" << kv.key.size()
                          << ") expected " << kv.value << ", got " << vals.size() << " value(s)";
                for (size_t j = 0; j < vals.size(); ++j) {
                    std::cerr << (j ? "," : " [") << " " << vals[j];
                }
                if (!vals.empty()) std::cerr << " ]";
                std::cerr << std::endl;
            }
        }
        std::cout << "Post-recovery: " << post_passed << "/" << kvs.size() << " keys found ("
                  << (100.0 * post_passed / kvs.size()) << "%), total values returned: "
                  << post_total_returned << std::endl;
        if (post_failed > 0) std::exit(1);
    }

    if (!nocleanup) {
        std::filesystem::remove_all(tmpDir, ec);
    } else {
        std::cout << "Replay test artifacts retained at: " << tmpDir << std::endl;
    }

    std::cout << "TRLMap replay test passed (" << kvs.size() << " keys, bitSpacePower=" << bsp
              << ", lookaheadBits=" << static_cast<int>(kLookaheadBits) << ")" << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "EXCEPTION in RunTRLMapReplayTests: " << e.what() << std::endl;
        std::exit(1);
    } catch (...) {
        std::cerr << "EXCEPTION in RunTRLMapReplayTests: unknown" << std::endl;
        std::exit(1);
    }
}

}  // namespace axiom
