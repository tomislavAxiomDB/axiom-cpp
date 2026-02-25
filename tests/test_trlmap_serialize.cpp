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

namespace axiom {

void RunTRLMapSerializeTests(std::optional<uint64_t> seed) {
    constexpr uint64_t kBitSpaceSize = 1024;  // single chunk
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
    constexpr size_t kBitmapBytes = 128;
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

void RunTRLMapReplayTests(std::optional<uint64_t> seed,
                          std::optional<int> bit_space_power,
                          std::optional<size_t> num_elements,
                          std::optional<int> lookahead_bits,
                          bool nocleanup) {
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
        TRLMap map(kBitSpaceSize, kLookaheadBits, kValueBits, 1, tmpDir, true);
        size_t warmupCount = kNumKVs / 2;
        size_t timedCount = kNumKVs - warmupCount;
        std::cout << "Warmup insertions: " << warmupCount << " (untimed)" << std::endl;
        std::cout << "Timed insertions:  " << timedCount << std::endl;
        for (size_t i = 0; i < warmupCount; i++) {
            map.Put(kvs[i].key.data(), kvs[i].key.size(), kvs[i].value);
        }
        auto insertStart = std::chrono::high_resolution_clock::now();
        for (size_t i = warmupCount; i < kNumKVs; i++) {
            map.Put(kvs[i].key.data(), kvs[i].key.size(), kvs[i].value);
        }
        auto insertEnd = std::chrono::high_resolution_clock::now();
        auto insertElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(insertEnd - insertStart);
        std::cout << "Put phase time: " << insertElapsed.count() << " ns ("
                  << insertElapsed.count() / 1000000.0 << " ms)" << std::endl;
        std::cout << "Average time per Put (timed): "
                  << (insertElapsed.count() / static_cast<double>(timedCount)) << " ns" << std::endl;
        // Verify pre-destroy
        size_t pre_passed = 0, pre_failed = 0, pre_total_returned = 0;
        for (size_t i = 0; i < kvs.size(); i++) {
            const KV& kv = kvs[i];
            auto vals = map.Get(kv.key.data(), kv.key.size());
            pre_total_returned += vals.size();
            bool found = false;
            for (uint16_t v : vals) { if (v == kv.value) { found = true; break; } }
            if (found) {
                pre_passed++;
            } else {
                pre_failed++;
                std::cerr << "Replay pre-destroy: kv[" << i << "] (keyLen=" << kv.key.size()
                          << ") expected " << kv.value << ", got " << vals.size() << " value(s)";
                for (size_t j = 0; j < vals.size(); ++j) {
                    std::cerr << (j ? "," : " [") << " " << vals[j];
                }
                if (!vals.empty()) std::cerr << " ]";
                std::cerr << std::endl;
            }
        }
        std::cout << "Pre-destroy: " << pre_passed << "/" << kvs.size() << " keys found ("
                  << (100.0 * pre_passed / kvs.size()) << "%), total values returned: "
                  << pre_total_returned << std::endl;
        if (pre_failed > 0) std::exit(1);
    }

    // Phase 2: Create new map (constructor replays from disk), verify all keys.
    {
        TRLMap map(kBitSpaceSize, kLookaheadBits, kValueBits, 1, tmpDir);
        size_t post_passed = 0, post_failed = 0, post_total_returned = 0;
        for (size_t i = 0; i < kvs.size(); i++) {
            const KV& kv = kvs[i];
            auto vals = map.Get(kv.key.data(), kv.key.size());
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
}

}  // namespace axiom
