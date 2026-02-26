#include <iostream>
#include <random>
#include <chrono>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <optional>
#include <map>
#include <set>
#include "trl_map.h"
#include "database.h"
#include "dump_metadata.h"
#include "bucket_metadata.h"
#include "varint.h"
#include <fcntl.h>
#include <unistd.h>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>
#include "../tests/test_shift_bits.h"
#include "../tests/test_trlmap_serialize.h"

// Perf FIFO control: send "enable" or "disable" to toggle perf sampling.
// Only active when /tmp/perf_ctl FIFO exists (i.e., perf was started with --control).
static void PerfControl(const char* cmd) {
    struct stat st;
    if (stat("/tmp/perf_ctl", &st) != 0) return;
    int fd = open("/tmp/perf_ctl", O_WRONLY);
    if (fd < 0) return;
    size_t len = strlen(cmd);
    ssize_t wr = write(fd, cmd, len);
    (void)wr;
    close(fd);
    // Wait for ack if available
    if (stat("/tmp/perf_ack", &st) == 0) {
        int afd = open("/tmp/perf_ack", O_RDONLY);
        if (afd >= 0) {
            char buf[8];
            ssize_t rd = read(afd, buf, sizeof(buf));
            (void)rd;
            close(afd);
        }
    }
}
static void PerfEnable()  { PerfControl("enable\n"); }
static void PerfDisable() { PerfControl("disable\n"); }

void PrintUsage(const char* programName) {
    std::cout << "Usage:" << std::endl;
    std::cout << "  " << programName << " --print-sizes" << std::endl;
    std::cout << "  " << programName << " --test-trlmap [num_threads] [num_elements]" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-get [--bit-space-power N] [--num-insertions N] [--lookahead-bits N] [--max-value N] [--seed N]" << std::endl;
    std::cout << "  " << programName << " --test-insertion [num_threads] [kv_pairs_per_thread] [wal_max_bytes] [wal_max_entries] [seed]" << std::endl;
    std::cout << "  " << programName << " --test-get [num_threads] [gets_per_thread] [seed] [num_keys_to_dump]" << std::endl;
    std::cout << "  " << programName << " --test-shift-bits" << std::endl;
    std::cout << "  " << programName << " --test-trlmap-serialize [seed] [bit-space-power] [num-elements] [lookahead-bits]" << std::endl;
    std::cout << "  " << programName << " --test-startup [data_directory]" << std::endl;
    std::cout << "  " << programName << " --inspect-chk <path_to_.chk_file>" << std::endl;
    std::cout << "  " << programName << " --dump-keys <bucket_id> <num_to_dump> [data_directory]" << std::endl;
    std::cout << "  " << programName << " --dump-prefix-info <bucket_id> [data_directory]" << std::endl;
    std::cout << "  " << programName << " --dump-chunk-separators <bucket_id> <chunk_index> [data_directory]" << std::endl;
    std::cout << "  " << programName << " --dump-bmeta <file_path>" << std::endl;
    std::cout << "  " << programName << " --dump-vpmeta <file_path>" << std::endl;
    std::cout << "  " << programName << " --dump-plmeta <file_path>" << std::endl;
    std::cout << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  --print-sizes              Print size information for TRLMap chunks" << std::endl;
    std::cout << "  --test-trlmap              Test TRLMap insertion performance" << std::endl;
    std::cout << "  --test-trlmap-get          Test TRLMap Get functionality with validation" << std::endl;
    std::cout << "  --test-insertion           Test Database Put operation with random key-value pairs" << std::endl;
    std::cout << "  --test-get                 Test Database Get operation with random keys" << std::endl;
    std::cout << "  --test-shift-bits          Test ShiftBitsRight function" << std::endl;
    std::cout << "  --test-trlmap-serialize    Test TRLMap serialize + persistence/replay (optional seed, bit-space-power, num-elements, lookahead-bits)" << std::endl;
    std::cout << "  --test-startup             Start database and print bucket statistics" << std::endl;
    std::cout << "  --dump-keys                Dump keys from a bucket (hex format)" << std::endl;
    std::cout << "  --dump-prefix-info         Dump prefix info (prefix, diff_depth, differentiator) for each page" << std::endl;
    std::cout << "  --dump-chunk-separators    Dump chunk separator data for a given chunk (hex format)" << std::endl;
    std::cout << "  --dump-bmeta               Dump bucket metadata file (fence entries)" << std::endl;
    std::cout << "  --dump-vpmeta               Dump valid pages metadata file (bitmap)" << std::endl;
    std::cout << "  --dump-plmeta               Dump prefix length metadata file (bitmap)" << std::endl;
    std::cout << std::endl;
    std::cout << "Arguments:" << std::endl;
    std::cout << "  num_threads                 Number of threads (default: 1)" << std::endl;
    std::cout << "  num_elements                Total number of elements for TRLMap test (default: 1024000000)" << std::endl;
    std::cout << "  --bit-space-power N         Power of 2 for TRLMap bit space size (default: 20)" << std::endl;
    std::cout << "  --num-insertions N          Number of (key, value) pairs to insert (default: 1000)" << std::endl;
    std::cout << "  --lookahead-bits N          Number of lookahead bits (default: 3)" << std::endl;
    std::cout << "  --max-value N               Maximum value that can be inserted (default: 63)" << std::endl;
    std::cout << "  --seed N                    Random seed for reproducible tests (optional)" << std::endl;
    std::cout << "  kv_pairs_per_thread         Number of key-value pairs per thread for insertion test (default: 1000)" << std::endl;
    std::cout << "  gets_per_thread             Number of Get operations per thread for Get test (default: 1000)" << std::endl;
    std::cout << "  wal_max_bytes               WAL buffer max bytes threshold (default: 64KB)" << std::endl;
    std::cout << "  wal_max_entries             WAL buffer max entries threshold (default: 1000)" << std::endl;
    std::cout << "  seed                        Random seed for reproducible tests (default: random)" << std::endl;
    std::cout << "  num_keys_to_dump            Number of keys to dump in hex format (default: 0, only from thread 0)" << std::endl;
    std::cout << "  bucket_id                   Bucket identifier (e.g., bucket-0)" << std::endl;
    std::cout << "  num_to_dump                 Number of keys to dump" << std::endl;
    std::cout << "  data_directory              Data directory path (default: ./test_data)" << std::endl;
    std::cout << "  file_path                   Path to metadata file to dump" << std::endl;
}

void TestTRLMap(int numThreads, int numElements) {
    std::cout << "=== TRLMap Insertion Test ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Total elements: " << numElements << std::endl;
    
    // Initialize TRL map with bit-space size of 2^29 and 3 bits of lookahead
    uint64_t bitSpaceSize = 1ULL << 29;
    axiom::TRLMap trlMap(bitSpaceSize, 3, 16);  // 3 bits lookahead, 16 bits value = 20 bits per entry total
    
    int elementsPerThread = numElements / numThreads;
    
    // Pre-generate thread seeds for randomness
    std::random_device rd;
    std::mt19937 masterRNG(rd());
    std::vector<uint64_t> threadSeeds(numThreads);
    for (int i = 0; i < numThreads; i++) {
        threadSeeds[i] = masterRNG();
    }
    
    // Record start time
    auto start = std::chrono::high_resolution_clock::now();
    
    // Track per-thread times
    std::vector<std::chrono::nanoseconds> threadTimes(numThreads);
    std::mutex timesMutex;
    
    // Launch threads
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            // Create RNG for this thread
            std::mt19937 rng(threadSeeds[threadID]);
            std::uniform_int_distribution<int> keyLenDist(24, 40);
            std::uniform_int_distribution<uint8_t> byteDist(0, 255);
            std::uniform_int_distribution<uint16_t> valueDist(1, 63);
            
            // Create key buffer with enough capacity for max key length (40 bytes)
            std::vector<uint8_t> key;
            key.reserve(41);
            
            // Record thread start time
            auto threadStart = std::chrono::high_resolution_clock::now();
            
            // Insert elements, generating keys on the fly
            for (int i = 0; i < elementsPerThread; i++) {
                // Clear key buffer but maintain capacity
                key.clear();
                
                // Randomly generate key length between 24 and 40 bytes
                int keyLen = keyLenDist(rng);
                
                // Generate random bytes and append to key buffer
                for (int j = 0; j < keyLen; j++) {
                    key.push_back(byteDist(rng));
                }
                
                // Randomly generate a value between 1 and 63
                uint16_t value = valueDist(rng);
                
                // Use Put to insert
                trlMap.Put(key.data(), key.size(), value);
            }
            
            // Record thread elapsed time
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            
            std::lock_guard<std::mutex> lock(timesMutex);
            threadTimes[threadID] = threadElapsed;
        });
    }
    
    // Wait for all threads to complete
    for (auto& t : threads) {
        t.join();
    }
    
    // Record end time
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    
    // Calculate per-thread averages and aggregate
    std::chrono::nanoseconds totalThreadTime(0);
    for (const auto& threadTime : threadTimes) {
        totalThreadTime += threadTime;
    }
    auto avgThreadTime = totalThreadTime / numThreads;
    auto avgPerThreadInsertion = avgThreadTime.count() / static_cast<double>(elementsPerThread);
    auto avgWallClockInsertion = elapsed.count() / static_cast<double>(numElements);
    
    // Log the time taken
    std::cout << "Inserted " << numElements << " elements using " << numThreads << " threads in " 
              << elapsed.count() << " ns (" 
              << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (per thread): " << avgPerThreadInsertion << " ns ("
              << avgPerThreadInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (wall-clock): " << avgWallClockInsertion << " ns ("
              << avgWallClockInsertion / 1000.0 << " microseconds)" << std::endl;
}

void TestTRLMapGet(int bitSpacePower, int numInsertions, uint8_t lookaheadBits, uint16_t maxValue, std::optional<uint64_t> seed = std::nullopt) {
    std::cout << "=== TRLMap Get Test Harness ===" << std::endl;
    std::cout << "Bit space size: 2^" << bitSpacePower << " = " << (1ULL << bitSpacePower) << std::endl;
    std::cout << "Number of insertions: " << numInsertions << std::endl;
    std::cout << "Lookahead bits: " << static_cast<int>(lookaheadBits) << std::endl;
    std::cout << "Max value: " << maxValue << std::endl;
    
    // Initialize TRLMap
    uint64_t bitSpaceSize = 1ULL << bitSpacePower;
    // Calculate valueBits needed to represent maxValue (need at least ceil(log2(maxValue+1)) bits)
    uint8_t valueBits = 0;
    uint16_t temp = maxValue;
    while (temp > 0) {
        valueBits++;
        temp >>= 1;
    }
    if (valueBits == 0) valueBits = 1;  // At least 1 bit
    axiom::TRLMap trlMap(bitSpaceSize, lookaheadBits, valueBits);
    
    // Initialize reference map: key -> set of values
    std::map<std::vector<uint8_t>, std::set<uint16_t>> referenceMap;
    
    // Initialize RNG
    std::mt19937 rng;
    if (seed.has_value()) {
        rng.seed(seed.value());
        std::cout << "Using seed: " << seed.value() << std::endl;
    } else {
        std::random_device rd;
        rng.seed(rd());
        std::cout << "Using random seed" << std::endl;
    }
    
    std::uniform_int_distribution<int> keyLenDist(24, 40);
    std::uniform_int_distribution<uint8_t> byteDist(0, 255);
    std::uniform_int_distribution<uint16_t> valueDist(1, maxValue);
    
    // Pre-generate all keys and values
    std::cout << std::endl << "=== Pre-generating Data ===" << std::endl;
    auto pregenStart = std::chrono::high_resolution_clock::now();
    struct KeyValuePair {
        std::vector<uint8_t> key;
        uint16_t value;
    };
    std::vector<KeyValuePair> pairs(numInsertions);
    for (int i = 0; i < numInsertions; i++) {
        int keyLen = keyLenDist(rng);
        pairs[i].key.resize(keyLen);
        for (int j = 0; j < keyLen; j++) {
            pairs[i].key[j] = byteDist(rng);
        }
        pairs[i].value = valueDist(rng);
    }
    auto pregenEnd = std::chrono::high_resolution_clock::now();
    auto pregenElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(pregenEnd - pregenStart);
    std::cout << "Pre-generated " << numInsertions << " (key, value) pairs in "
              << pregenElapsed.count() / 1000000.0 << " ms" << std::endl;
    
    // Insertion phase — warm up first, then time the last K insertions
    int warmupCount = numInsertions / 2;
    int timedCount = numInsertions - warmupCount;
    
    std::cout << std::endl << "=== Insertion Phase ===" << std::endl;
    std::cout << "Warmup insertions: " << warmupCount << " (untimed)" << std::endl;
    std::cout << "Timed insertions:  " << timedCount << std::endl;
    
    for (int i = 0; i < warmupCount; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }
    
    PerfEnable();
    auto insertStart = std::chrono::high_resolution_clock::now();
    
    for (int i = warmupCount; i < numInsertions; i++) {
        trlMap.Put(pairs[i].key.data(), pairs[i].key.size(), pairs[i].value);
    }
    
    auto insertEnd = std::chrono::high_resolution_clock::now();
    PerfDisable();
    auto insertElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(insertEnd - insertStart);
    
    // Build reference map (outside timed section)
    auto refmapStart = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < numInsertions; i++) {
        referenceMap[pairs[i].key].insert(pairs[i].value);
    }
    auto refmapEnd = std::chrono::high_resolution_clock::now();
    auto refmapElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(refmapEnd - refmapStart);
    std::cout << "Built reference map in " << refmapElapsed.count() / 1000000.0 << " ms" << std::endl;
    
    std::cout << "Inserted " << numInsertions << " total (" << timedCount << " timed) in " 
              << insertElapsed.count() << " ns (" 
              << insertElapsed.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (timed): " 
              << (insertElapsed.count() / static_cast<double>(timedCount)) << " ns" << std::endl;
    std::cout << "Unique keys: " << referenceMap.size() << std::endl;
    
    // Dump chunk 0 to see what was actually stored
    std::cout << std::endl << "=== Chunk Dump After Insertions ===" << std::endl;
    trlMap.DumpChunk(0);
    std::cout << std::endl;
    
    // Pre-collect keys for Get benchmark (outside timed section)
    std::vector<const std::vector<uint8_t>*> keysToGet;
    keysToGet.reserve(referenceMap.size());
    for (const auto& [key, values] : referenceMap) {
        keysToGet.push_back(&key);
    }
    int totalKeys = static_cast<int>(keysToGet.size());
    
    // Get phase — time ONLY trlMap.Get() calls
    std::cout << std::endl << "=== Get Phase ===" << std::endl;
    std::vector<std::vector<uint16_t>> allResults(totalKeys);
    PerfEnable();
    auto testStart = std::chrono::high_resolution_clock::now();
    
    for (int i = 0; i < totalKeys; i++) {
        allResults[i] = trlMap.Get(keysToGet[i]->data(), keysToGet[i]->size());
    }
    
    auto testEnd = std::chrono::high_resolution_clock::now();
    PerfDisable();
    auto testElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(testEnd - testStart);
    
    std::cout << "Get phase time: " << testElapsed.count() << " ns (" 
              << testElapsed.count() / 1000000.0 << " ms)" << std::endl;
    if (totalKeys > 0) {
        std::cout << "Average time per Get: " 
                  << (testElapsed.count() / static_cast<double>(totalKeys)) << " ns" << std::endl;
    }
    
    // Verification phase (outside timed section)
    std::cout << std::endl << "=== Verification Phase ===" << std::endl;
    int passedKeys = 0;
    int failedKeys = 0;
    int totalExpectedValues = 0;
    int totalReturnedValues = 0;
    int missingValues = 0;
    
    int idx = 0;
    for (const auto& [key, expectedValues] : referenceMap) {
        totalExpectedValues += expectedValues.size();
        totalReturnedValues += allResults[idx].size();
        
        // Convert returned vector to set for comparison
        std::set<uint16_t> returnedSet(allResults[idx].begin(), allResults[idx].end());
        
        // Check if all expected values are present in returned set
        bool allPresent = true;
        std::vector<uint16_t> missing;
        for (uint16_t expectedValue : expectedValues) {
            if (returnedSet.find(expectedValue) == returnedSet.end()) {
                allPresent = false;
                missing.push_back(expectedValue);
            }
        }
        
        if (allPresent) {
            passedKeys++;
        } else {
            failedKeys++;
            missingValues += missing.size();
            
            std::cout << "FAILED for key (length " << key.size() << "):" << std::endl;
            std::cout << "  Expected values: ";
            for (uint16_t v : expectedValues) {
                std::cout << v << " ";
            }
            std::cout << std::endl;
            std::cout << "  Returned values: ";
            for (uint16_t v : allResults[idx]) {
                std::cout << v << " ";
            }
            std::cout << std::endl;
            std::cout << "  Missing values: ";
            for (uint16_t v : missing) {
                std::cout << v << " ";
            }
            std::cout << std::endl;
        }
        idx++;
    }
    
    // Print results
    std::cout << std::endl << "=== Test Results ===" << std::endl;
    std::cout << "Total keys tested: " << totalKeys << std::endl;
    std::cout << "Passed keys: " << passedKeys << " (" 
              << (100.0 * passedKeys / totalKeys) << "%)" << std::endl;
    std::cout << "Failed keys: " << failedKeys << " (" 
              << (100.0 * failedKeys / totalKeys) << "%)" << std::endl;
    std::cout << "Total expected values: " << totalExpectedValues << std::endl;
    std::cout << "Total returned values: " << totalReturnedValues << std::endl;
    std::cout << "Missing values: " << missingValues << std::endl;
    
    if (failedKeys == 0) {
        std::cout << std::endl << "All tests PASSED!" << std::endl;
    } else {
        std::cout << std::endl << "Some tests FAILED!" << std::endl;
    }
    std::cout << "L0 log buffer size (bytes): " << trlMap.GetL0LogBufferSize() << std::endl;
}

void TestInsertion(int numThreads, int kvPairsPerThread, size_t walMaxBytes = 64 * 1024, size_t walMaxEntries = 1000, std::optional<uint64_t> seed = std::nullopt, size_t numKeysToDump = 0) {
    std::cout << "=== Database Insertion Test ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Key-value pairs per thread: " << kvPairsPerThread << std::endl;
    std::cout << "Total key-value pairs: " << (numThreads * kvPairsPerThread) << std::endl;
    std::cout << "WAL max bytes: " << walMaxBytes << " (" << (walMaxBytes / 1024.0) << " KB)" << std::endl;
    std::cout << "WAL max entries: " << walMaxEntries << std::endl;
    
    // Configure database
    axiom::DatabaseConfig config;
    config.data_directory = "./test_data";
    config.num_memtables = 4;
    // config.num_memtables = 8;
    // config.num_memtables = 16;
    config.max_memtable_size = 64 * 1024 * 1024; // 64 MiB
    // config.max_memtable_size = 128 * 1024 * 1024; // 64 MiB
    // config.max_memtable_size = 256 * 1024 * 1024; // 64 MiB
    config.pages_before_flush = 16; // Must be power of 2, divisible by 8
    config.num_flush_threads = 1;
    config.wal_max_bytes_threshold = walMaxBytes;
    config.wal_max_entries_threshold = walMaxEntries;
    
    // Create database instance
    axiom::Database db(config);
    
    // Pre-generate thread seeds for randomness
    std::vector<uint64_t> threadSeeds(numThreads);
    if (seed.has_value()) {
        // Each thread gets base_seed + threadID
        uint64_t baseSeed = seed.value();
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = baseSeed + i;
        }
        std::cout << "Using base seed: " << baseSeed << " (threads get seeds " << baseSeed << " to " << (baseSeed + numThreads - 1) << ")" << std::endl;
    } else {
        std::random_device rd;
        std::mt19937 masterRNG(rd());
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = masterRNG();
        }
        std::cout << "Using random seeds" << std::endl;
    }
    
    // Record start time
    auto start = std::chrono::high_resolution_clock::now();
    
    // Track per-thread statistics
    std::vector<std::chrono::nanoseconds> threadTimes(numThreads);
    std::vector<int> threadErrors(numThreads, 0);
    std::mutex statsMutex;
    
    // Launch threads
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            // Create RNG for this thread
            std::mt19937 rng(threadSeeds[threadID]);
            std::uniform_int_distribution<int> keyLenDist(8, 64);
            std::uniform_int_distribution<int> valueLenDist(16, 256);
            std::uniform_int_distribution<uint8_t> byteDist(0, 255);
            
            // Record thread start time
            auto threadStart = std::chrono::high_resolution_clock::now();
            
            int errorCount = 0;
            
            // Insert key-value pairs
            for (int i = 0; i < kvPairsPerThread; i++) {
                // Generate random key
                int keyLen = keyLenDist(rng);
                std::vector<uint8_t> key(keyLen);
                for (int j = 0; j < keyLen; j++) {
                    key[j] = byteDist(rng);
                }
                
                // Dump key if requested (only from thread 0)
                if (threadID == 0 && static_cast<size_t>(i) < numKeysToDump) {
                    std::ostringstream oss;
                    oss << std::hex << std::setfill('0');
                    for (size_t j = 0; j < key.size(); j++) {
                        oss << std::setw(2) << static_cast<unsigned int>(key[j]);
                    }
                    std::cout << oss.str() << std::endl;
                }
                
                // Generate random value
                int valueLen = valueLenDist(rng);
                std::vector<uint8_t> value(valueLen);
                for (int j = 0; j < valueLen; j++) {
                    value[j] = byteDist(rng);
                }
                
                // Insert into database
                std::error_code error = db.Put(key.data(), key.size(), value.data(), value.size());
                if (error) {
                    errorCount++;
                }
            }
            
            // Record thread elapsed time
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            
            std::lock_guard<std::mutex> lock(statsMutex);
            threadTimes[threadID] = threadElapsed;
            threadErrors[threadID] = errorCount;
        });
    }
    
    // Wait for all threads to complete
    for (auto& t : threads) {
        t.join();
    }
    
    // Record end time
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    
    // Calculate statistics
    std::chrono::nanoseconds totalThreadTime(0);
    int totalErrors = 0;
    for (size_t i = 0; i < threadTimes.size(); i++) {
        totalThreadTime += threadTimes[i];
        totalErrors += threadErrors[i];
    }
    
    int totalPairs = numThreads * kvPairsPerThread;
    auto avgThreadTime = totalThreadTime / numThreads;
    auto avgPerThreadInsertion = avgThreadTime.count() / static_cast<double>(kvPairsPerThread);
    auto avgWallClockInsertion = elapsed.count() / static_cast<double>(totalPairs);
    
    // Print results
    std::cout << "Inserted " << totalPairs << " key-value pairs using " << numThreads << " threads in " 
              << elapsed.count() << " ns (" 
              << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (per thread): " << avgPerThreadInsertion << " ns ("
              << avgPerThreadInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per insertion (wall-clock): " << avgWallClockInsertion << " ns ("
              << avgWallClockInsertion / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total errors: " << totalErrors << " out of " << totalPairs << " insertions" << std::endl;
    
    // Force flush all memtables to SSTables before shutdown
    std::cout << "Forcing flush of all memtables to SSTables..." << std::endl;
    db.ForceFlush();
    std::cout << "Flush complete." << std::endl;
    
    // Print bucket metadata summary stats
    db.PrintBucketStats();
    
    // Shutdown database gracefully
    db.Shutdown();
}

void TestGet(int numThreads, int getsPerThread, std::optional<uint64_t> seed = std::nullopt, size_t numKeysToDump = 0) {
    std::cout << "=== Database Get Test ===" << std::endl;
    std::cout << "Threads: " << numThreads << std::endl;
    std::cout << "Get operations per thread: " << getsPerThread << std::endl;
    std::cout << "Total Get operations: " << (numThreads * getsPerThread) << std::endl;
    
    // Configure database (same as insertion test)
    axiom::DatabaseConfig config;
    config.data_directory = "./test_data";
    config.num_memtables = 4;
    config.max_memtable_size = 64 * 1024 * 1024; // 64 MiB
    config.pages_before_flush = 16;
    config.num_flush_threads = 1;
    
    // Create database instance (will load existing data)
    axiom::Database db(config);
    
    // Pre-generate thread seeds for randomness (same as insertion test)
    std::vector<uint64_t> threadSeeds(numThreads);
    if (seed.has_value()) {
        // Each thread gets base_seed + threadID
        uint64_t baseSeed = seed.value();
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = baseSeed + i;
        }
        std::cout << "Using base seed: " << baseSeed << " (threads get seeds " << baseSeed << " to " << (baseSeed + numThreads - 1) << ")" << std::endl;
    } else {
        std::random_device rd;
        std::mt19937 masterRNG(rd());
        for (int i = 0; i < numThreads; i++) {
            threadSeeds[i] = masterRNG();
        }
        std::cout << "Using random seeds" << std::endl;
    }
    
    // Record start time
    auto start = std::chrono::high_resolution_clock::now();
    
    // Track per-thread statistics
    std::vector<std::chrono::nanoseconds> threadTimes(numThreads);
    std::vector<int> threadFound(numThreads, 0);
    std::vector<int> threadNotFound(numThreads, 0);
    std::vector<int> threadErrors(numThreads, 0);
    std::mutex statsMutex;
    
    // Launch threads
    std::vector<std::thread> threads;
    for (int threadID = 0; threadID < numThreads; threadID++) {
        threads.emplace_back([&, threadID]() {
            // Create RNG for this thread (same distribution as insertion test)
            std::mt19937 rng(threadSeeds[threadID]);
            std::uniform_int_distribution<int> keyLenDist(8, 64);
            std::uniform_int_distribution<int> valueLenDist(16, 256);
            std::uniform_int_distribution<uint8_t> byteDist(0, 255);
            
            // Record thread start time
            auto threadStart = std::chrono::high_resolution_clock::now();
            
            int foundCount = 0;
            int notFoundCount = 0;
            int errorCount = 0;
            
            // Perform Get operations
            for (int i = 0; i < getsPerThread; i++) {
                // Generate random key (same distribution as insertion test)
                int keyLen = keyLenDist(rng);
                std::vector<uint8_t> key(keyLen);
                for (int j = 0; j < keyLen; j++) {
                    key[j] = byteDist(rng);
                }
                
                // Dump key if requested (only from thread 0)
                if (threadID == 0 && static_cast<size_t>(i) < numKeysToDump) {
                    std::ostringstream oss;
                    oss << std::hex << std::setfill('0');
                    for (size_t j = 0; j < key.size(); j++) {
                        oss << std::setw(2) << static_cast<unsigned int>(key[j]);
                    }
                    std::cout << oss.str() << std::endl;
                }
                
                // Generate random value to keep RNG state in sync with insertion test
                // (even though we don't use it for Get operations)
                int valueLen = valueLenDist(rng);
                std::vector<uint8_t> value(valueLen);
                for (int j = 0; j < valueLen; j++) {
                    value[j] = byteDist(rng);
                }
                
                // Perform Get operation
                std::vector<uint8_t> value_out;
                std::error_code error;
                bool found = db.Get(key.data(), key.size(), value_out, error);
                
                if (error) {
                    errorCount++;
                } else if (found) {
                    foundCount++;
                } else {
                    notFoundCount++;
                    // Print the key that wasn't found
                    std::ostringstream oss;
                    oss << std::hex << std::setfill('0');
                    for (size_t j = 0; j < key.size(); j++) {
                        oss << std::setw(2) << static_cast<unsigned int>(key[j]);
                    }
                    std::cout << "Key not found: " << oss.str() << std::endl;
                }
            }
            
            // Record thread elapsed time
            auto threadEnd = std::chrono::high_resolution_clock::now();
            auto threadElapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(threadEnd - threadStart);
            
            std::lock_guard<std::mutex> lock(statsMutex);
            threadTimes[threadID] = threadElapsed;
            threadFound[threadID] = foundCount;
            threadNotFound[threadID] = notFoundCount;
            threadErrors[threadID] = errorCount;
        });
    }
    
    // Wait for all threads to complete
    for (auto& t : threads) {
        t.join();
    }
    
    // Record end time
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    
    // Calculate statistics
    std::chrono::nanoseconds totalThreadTime(0);
    int totalFound = 0;
    int totalNotFound = 0;
    int totalErrors = 0;
    for (size_t i = 0; i < threadTimes.size(); i++) {
        totalThreadTime += threadTimes[i];
        totalFound += threadFound[i];
        totalNotFound += threadNotFound[i];
        totalErrors += threadErrors[i];
    }
    
    int totalGets = numThreads * getsPerThread;
    auto avgThreadTime = totalThreadTime / numThreads;
    auto avgPerThreadGet = avgThreadTime.count() / static_cast<double>(getsPerThread);
    auto avgWallClockGet = elapsed.count() / static_cast<double>(totalGets);
    
    // Print results
    std::cout << "Performed " << totalGets << " Get operations using " << numThreads << " threads in " 
              << elapsed.count() << " ns (" 
              << elapsed.count() / 1000000.0 << " ms) (wall-clock)" << std::endl;
    std::cout << "Average time per thread: " << avgThreadTime.count() << " ns ("
              << avgThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per Get (per thread): " << avgPerThreadGet << " ns ("
              << avgPerThreadGet / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Total CPU time across all threads: " << totalThreadTime.count() << " ns ("
              << totalThreadTime.count() / 1000000.0 << " ms)" << std::endl;
    std::cout << "Average time per Get (wall-clock): " << avgWallClockGet << " ns ("
              << avgWallClockGet / 1000.0 << " microseconds)" << std::endl;
    std::cout << "Keys successfully found: " << totalFound << " (" 
              << (100.0 * totalFound / totalGets) << "%)" << std::endl;
    std::cout << "Keys not found: " << totalNotFound << " (" 
              << (100.0 * totalNotFound / totalGets) << "%)" << std::endl;
    std::cout << "Errors: " << totalErrors << " (" 
              << (100.0 * totalErrors / totalGets) << "%)" << std::endl;
    
    // Shutdown database gracefully
    db.Shutdown();
}

void DumpKeys(const std::string& bucket_id, size_t num_to_dump, const std::string& data_directory) {
    std::cout << "=== Dumping Keys from Bucket ===" << std::endl;
    std::cout << "Bucket ID: " << bucket_id << std::endl;
    std::cout << "Number of keys to dump: " << num_to_dump << std::endl;
    std::cout << "Data directory: " << data_directory << std::endl;
    std::cout << std::endl;
    
    // Load bucket metadata
    axiom::BucketMetadata metadata;
    std::error_code error = metadata.load_from_disk(data_directory, bucket_id);
    if (error) {
        std::cerr << "Error loading bucket metadata: " << error.message() << std::endl;
        return;
    }
    
    size_t keys_dumped = 0;
    size_t total_pages = metadata.num_pages();
    
    // Allocate aligned buffer for O_DIRECT (reused across pages)
    void* aligned_buffer_raw = nullptr;
    if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
        std::cerr << "Error: Failed to allocate aligned buffer" << std::endl;
        return;
    }
    uint8_t* page_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
    
    // Helper function to read a page (can read both base and overflow pages)
    auto read_page = [&](size_t page_idx, ssize_t* bytes_read_out) -> bool {
        if (page_idx >= total_pages) {
            return false;
        }
        
        std::string sstable_path = metadata.get_sstable_path(page_idx, data_directory);
        size_t page_offset_in_sstable = metadata.get_page_offset_in_sstable(page_idx);
        
        int fd = open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
        if (fd < 0) {
            return false;
        }
        
        off_t seek_offset = static_cast<off_t>(page_offset_in_sstable * 4096);
        if (lseek(fd, seek_offset, SEEK_SET) < 0) {
            close(fd);
            return false;
        }
        
        ssize_t bytes_read = read(fd, page_buffer, 4096);
        close(fd);
        
        if (bytes_read < 0) {
            return false;
        }
        
        *bytes_read_out = bytes_read;
        return true;
    };
    
    // Iterate through all pages sequentially (base and overflow)
    size_t current_page = 0;
    size_t pos = 0;
    ssize_t current_bytes_read = 0;
    bool page_loaded = false;
    
    while (current_page < total_pages && keys_dumped < num_to_dump) {
        // Load current page if not loaded
        if (!page_loaded) {
            // Find next base page to start from
            while (current_page < total_pages && !metadata.is_page_valid(current_page)) {
                current_page++;
            }
            if (current_page >= total_pages) {
                break;
            }
            
            if (!read_page(current_page, &current_bytes_read)) {
                current_page++;
                continue;
            }
            
            if (current_bytes_read < 2) {
                current_page++;
                continue;
            }
            
            // Skip first 2 bytes (header) on base pages
            pos = 2;
            page_loaded = true;
        }
        
        // Extract keys from current position
        while (pos < static_cast<size_t>(current_bytes_read) && keys_dumped < num_to_dump) {
            // Decode key length varint (may span pages)
            uint32_t key_len = 0;
            size_t key_len_bytes = 0;
            bool key_len_complete = false;
            size_t key_varint_pos = pos;
            
            while (!key_len_complete && key_len_bytes < axiom::VARINT_MAX_BYTES) {
                if (key_varint_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // // Skip first 2 bytes if base page, otherwise start at 0
                    // key_varint_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                    key_varint_pos = 2;
                }
                
                key_len = key_len << 7 | (page_buffer[key_varint_pos] & 0x7F);
                if (!(page_buffer[key_varint_pos] & 0x80)) {
                    key_len_complete = true;
                }
                key_len_bytes++;
                key_varint_pos++;
            }
            
            if (!key_len_complete) {
                break;  // Invalid varint, move to next page
            }
            
            pos = key_varint_pos;
            
            // Read key bytes (may span pages)
            std::vector<uint8_t> key;
            key.reserve(key_len);
            size_t key_bytes_read = 0;
            size_t key_pos = pos;
            
            while (key_bytes_read < key_len) {
                if (key_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // Skip first 2 bytes if base page, otherwise start at 0
                    key_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                }
                
                size_t bytes_to_read = std::min(static_cast<size_t>(key_len - key_bytes_read), 
                                                static_cast<size_t>(current_bytes_read - key_pos));
                key.insert(key.end(), page_buffer + key_pos, page_buffer + key_pos + bytes_to_read);
                key_bytes_read += bytes_to_read;
                key_pos += bytes_to_read;
            }
            
            pos = key_pos;
            
            // Print key in hex format
            std::ostringstream oss;
            oss << std::hex << std::setfill('0');
            for (size_t i = 0; i < key.size(); i++) {
                oss << std::setw(2) << static_cast<unsigned int>(key[i]);
            }
            std::cout << oss.str() << std::endl;
            keys_dumped++;
            
            // Decode value length varint (may span pages)
            uint32_t value_len = 0;
            size_t value_len_bytes = 0;
            bool value_len_complete = false;
            size_t value_varint_pos = pos;
            
            while (!value_len_complete && value_len_bytes < axiom::VARINT_MAX_BYTES) {
                if (value_varint_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // Skip first 2 bytes if base page, otherwise start at 0
                    value_varint_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                }
                
                value_len = value_len << 7 | (page_buffer[value_varint_pos] & 0x7F);
                if (!(page_buffer[value_varint_pos] & 0x80)) {
                    value_len_complete = true;
                }
                value_len_bytes++;
                value_varint_pos++;
            }
            
            if (!value_len_complete) {
                break;  // Invalid varint, move to next page
            }
            
            pos = value_varint_pos;
            
            // Skip value bytes (may span pages)
            size_t value_bytes_skipped = 0;
            size_t value_pos = pos;
            
            while (value_bytes_skipped < value_len) {
                if (value_pos >= static_cast<size_t>(current_bytes_read)) {
                    // Need to read next page
                    current_page++;
                    if (current_page >= total_pages) {
                        goto done;
                    }
                    if (!read_page(current_page, &current_bytes_read)) {
                        goto done;
                    }
                    // Skip first 2 bytes if base page, otherwise start at 0
                    value_pos = metadata.is_page_valid(current_page) ? 2 : 0;
                }
                
                size_t bytes_to_skip = std::min(static_cast<size_t>(value_len - value_bytes_skipped),
                                                static_cast<size_t>(current_bytes_read - value_pos));
                value_bytes_skipped += bytes_to_skip;
                value_pos += bytes_to_skip;
            }
            
            // Update position for next key (starts immediately after value)
            pos = value_pos;
            page_loaded = true;  // Page is still loaded
        }
        
        // Move to next base page
        current_page++;
        page_loaded = false;
    }
    
done:
    free(aligned_buffer_raw);
    
    std::cout << std::endl;
    std::cout << "Dumped " << keys_dumped << " keys" << std::endl;
}

void DumpPrefixInfo(const std::string& bucket_id, const std::string& data_directory) {
    // Load bucket metadata
    axiom::BucketMetadata metadata;
    std::error_code error = metadata.load_from_disk(data_directory, bucket_id);
    if (error) {
        std::cerr << "Error loading bucket metadata: " << error.message() << std::endl;
        return;
    }
    
    size_t total_pages = metadata.num_pages();
    
    // Iterate through all pages and dump prefix info
    for (size_t page_index = 0; page_index < total_pages; page_index++) {
        // Get prefix bytes
        std::vector<uint8_t> prefix = metadata.get_prefix(page_index);
        
        // Get diff_depth
        uint32_t diff_depth = metadata.get_diff_depth(page_index);
        
        // Get differentiator
        uint8_t differentiator = metadata.get_differentiator(page_index);
        
        // Output: page_index: <prefix_hex> diff_depth=<number> differentiator=<hex>
        std::cout << page_index << ": ";
        
        // Print prefix bytes in hex
        std::ostringstream prefix_oss;
        prefix_oss << std::hex << std::setfill('0');
        for (size_t i = 0; i < prefix.size(); i++) {
            prefix_oss << std::setw(2) << static_cast<unsigned int>(prefix[i]);
        }
        std::cout << prefix_oss.str();
        
        // Print diff_depth as decimal number
        std::cout << " diff_depth=" << std::dec << diff_depth;
        
        // Print differentiator in hex
        std::cout << " differentiator=" << std::hex << std::setfill('0') << std::setw(2) 
                  << static_cast<unsigned int>(differentiator) << std::dec;
        
        std::cout << std::endl;
    }
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        PrintUsage(argv[0]);
        return 1;
    }
    
    std::string mode = argv[1];
    
    // Handle --print-sizes
    if (mode == "--print-sizes") {
        // Create a temporary TRLMap to access Chunk size
        axiom::TRLMap tempMap(1024, 8, 16);  // Default: 8 lookahead bits, 16 value bits
        // Use offsetof or create a test chunk
        struct TestChunk {
            uint8_t* data;
            uint32_t size;
            uint32_t capacity;
        };
        std::cout << "sizeof(uint8_t*): " << sizeof(uint8_t*) << " bytes" << std::endl;
        std::cout << "sizeof(uint32_t): " << sizeof(uint32_t) << " bytes" << std::endl;
        std::cout << "sizeof(std::atomic<uint8_t>): " << sizeof(std::atomic<uint8_t>) << " bytes" << std::endl;
        std::cout << "sizeof(TestChunk): " << sizeof(TestChunk) << " bytes" << std::endl;
        std::cout << "Expected Chunk size: " << (sizeof(uint8_t*) + sizeof(uint32_t) + sizeof(uint32_t)) << " bytes" << std::endl;
        return 0;
    }
    
    // Handle --test-shift-bits
    if (mode == "--test-shift-bits") {
        RunShiftBitsTests();
        return 0;
    }
    // Handle --test-trlmap-serialize
    if (mode == "--test-trlmap-serialize") {
        std::optional<uint64_t> seed = std::nullopt;
        std::optional<int> bit_space_power = std::nullopt;
        std::optional<size_t> num_elements = std::nullopt;
        std::optional<int> lookahead_bits = std::nullopt;
        bool nocleanup = false;
        int positional = 0;
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            if (arg == "--nocleanup") {
                nocleanup = true;
                continue;
            }
            try {
                switch (positional) {
                    case 0: seed = static_cast<uint64_t>(std::stoull(arg)); break;
                    case 1: bit_space_power = std::stoi(arg); break;
                    case 2: num_elements = static_cast<size_t>(std::stoull(arg)); break;
                    case 3: lookahead_bits = std::stoi(arg); break;
                    default:
                        std::cerr << "Too many positional arguments" << std::endl;
                        return 1;
                }
            } catch (...) {
                std::cerr << "Invalid argument: " << arg << std::endl;
                return 1;
            }
            positional++;
        }
        axiom::RunTRLMapSerializeTests(seed);
        axiom::RunTRLMapSerializeTwoChunkTests(seed);
        axiom::RunTRLMapReplayTests(seed, bit_space_power, num_elements, lookahead_bits, nocleanup);
        return 0;
    }
    // Handle --test-trlmap
    if (mode == "--test-trlmap") {
        int numThreads = 1;
        int numElements = 1 << 28;  // 2^28 = 268435456
        
        if (argc > 2) {
            numThreads = std::atoi(argv[2]);
            if (numThreads < 1) {
                std::cerr << "Error: Thread count must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 3) {
            numElements = std::atoi(argv[3]);
            if (numElements < 1) {
                std::cerr << "Error: Number of elements must be >= 1" << std::endl;
                return 1;
            }
        }
        
        TestTRLMap(numThreads, numElements);
        return 0;
    }
    
    // Handle --test-trlmap-get
    if (mode == "--test-trlmap-get") {
        int bitSpacePower = 20;
        int numInsertions = 1000;
        uint8_t lookaheadBits = 3;
        uint16_t maxValue = 63;
        std::optional<uint64_t> seed = std::nullopt;
        
        // Parse named flags
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            
            if (arg == "--bit-space-power" || arg == "-b") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --bit-space-power requires a value" << std::endl;
                    return 1;
                }
                bitSpacePower = std::atoi(argv[++i]);
                if (bitSpacePower < 1 || bitSpacePower > 63) {
                    std::cerr << "Error: Bit space power must be between 1 and 63" << std::endl;
                    return 1;
                }
            } else if (arg == "--num-insertions" || arg == "-n") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --num-insertions requires a value" << std::endl;
                    return 1;
                }
                numInsertions = std::atoi(argv[++i]);
                if (numInsertions < 1) {
                    std::cerr << "Error: Number of insertions must be >= 1" << std::endl;
                    return 1;
                }
            } else if (arg == "--lookahead-bits" || arg == "-l") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --lookahead-bits requires a value" << std::endl;
                    return 1;
                }
                int lookaheadBitsInt = std::atoi(argv[++i]);
                if (lookaheadBitsInt < 1 || lookaheadBitsInt > 255) {
                    std::cerr << "Error: Lookahead bits must be between 1 and 255" << std::endl;
                    return 1;
                }
                lookaheadBits = static_cast<uint8_t>(lookaheadBitsInt);
            } else if (arg == "--max-value" || arg == "-m") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --max-value requires a value" << std::endl;
                    return 1;
                }
                int maxValueInt = std::atoi(argv[++i]);
                if (maxValueInt < 1 || maxValueInt > 65535) {
                    std::cerr << "Error: Max value must be between 1 and 65535" << std::endl;
                    return 1;
                }
                maxValue = static_cast<uint16_t>(maxValueInt);
            } else if (arg == "--seed" || arg == "-s") {
                if (i + 1 >= argc) {
                    std::cerr << "Error: --seed requires a value" << std::endl;
                    return 1;
                }
                seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            } else {
                std::cerr << "Error: Unknown argument '" << arg << "'" << std::endl;
                std::cerr << "Usage: --test-trlmap-get [--bit-space-power N] [--num-insertions N] [--lookahead-bits N] [--max-value N] [--seed N]" << std::endl;
                return 1;
            }
        }
        
        TestTRLMapGet(bitSpacePower, numInsertions, lookaheadBits, maxValue, seed);
        return 0;
    }
    
    // Handle --test-insertion
    if (mode == "--test-insertion") {
        int numThreads = 1;
        int kvPairsPerThread = 1000;
        size_t walMaxBytes = 64 * 1024; // 64 KB default
        size_t walMaxEntries = 1000;
        
        if (argc > 2) {
            numThreads = std::atoi(argv[2]);
            if (numThreads < 1) {
                std::cerr << "Error: Thread count must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 3) {
            kvPairsPerThread = std::atoi(argv[3]);
            if (kvPairsPerThread < 1) {
                std::cerr << "Error: Key-value pairs per thread must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 4) {
            walMaxBytes = static_cast<size_t>(std::atoi(argv[4]));
            if (walMaxBytes < 1) {
                std::cerr << "Error: WAL max bytes must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 5) {
            walMaxEntries = static_cast<size_t>(std::atoi(argv[5]));
            if (walMaxEntries < 1) {
                std::cerr << "Error: WAL max entries must be >= 1" << std::endl;
                return 1;
            }
        }
        
        std::optional<uint64_t> seed = std::nullopt;
        if (argc > 6) {
            seed = static_cast<uint64_t>(std::strtoull(argv[6], nullptr, 10));
        }
        
        size_t numKeysToDump = 0;
        if (argc > 7) {
            numKeysToDump = static_cast<size_t>(std::atoi(argv[7]));
        }
        
        TestInsertion(numThreads, kvPairsPerThread, walMaxBytes, walMaxEntries, seed, numKeysToDump);
        return 0;
    }
    
    // Handle --test-get
    if (mode == "--test-get") {
        int numThreads = 1;
        int getsPerThread = 1000;
        
        if (argc > 2) {
            numThreads = std::atoi(argv[2]);
            if (numThreads < 1) {
                std::cerr << "Error: Thread count must be >= 1" << std::endl;
                return 1;
            }
        }
        
        if (argc > 3) {
            getsPerThread = std::atoi(argv[3]);
            if (getsPerThread < 1) {
                std::cerr << "Error: Get operations per thread must be >= 1" << std::endl;
                return 1;
            }
        }
        
        std::optional<uint64_t> seed = std::nullopt;
        if (argc > 4) {
            seed = static_cast<uint64_t>(std::strtoull(argv[4], nullptr, 10));
        }
        
        size_t numKeysToDump = 0;
        if (argc > 5) {
            numKeysToDump = static_cast<size_t>(std::atoi(argv[5]));
        }
        
        TestGet(numThreads, getsPerThread, seed, numKeysToDump);
        return 0;
    }
    
    // Handle --test-startup
    if (mode == "--test-startup") {
        std::string data_directory = "./test_data";
        if (argc >= 3) {
            data_directory = argv[2];
        }
        
        std::cout << "=== Database Startup Test ===" << std::endl;
        std::cout << "Data directory: " << data_directory << std::endl;
        std::cout << std::endl;
        
        axiom::DatabaseConfig config;
        config.data_directory = data_directory;
        
        // Create database instance (will load bucket metadata and print stats)
        axiom::Database db(config);
        
        // Shutdown database
        db.Shutdown();
        
        std::cout << "Database shutdown complete." << std::endl;
        return 0;
    }
    
    // Handle --dump-keys
    if (mode == "--dump-keys") {
        if (argc < 3) {
            std::cerr << "Error: --dump-keys requires bucket_id and num_to_dump" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        std::string bucket_id = argv[2];
        size_t num_to_dump = 0;
        
        if (argc < 4) {
            std::cerr << "Error: --dump-keys requires num_to_dump" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        num_to_dump = static_cast<size_t>(std::atoi(argv[3]));
        if (num_to_dump < 1) {
            std::cerr << "Error: num_to_dump must be >= 1" << std::endl;
            return 1;
        }
        
        std::string data_directory = "./test_data";
        if (argc > 4) {
            data_directory = argv[4];
        }
        
        DumpKeys(bucket_id, num_to_dump, data_directory);
        return 0;
    }
    
    // Handle --dump-prefix-info
    if (mode == "--dump-prefix-info") {
        if (argc < 3) {
            std::cerr << "Error: --dump-prefix-info requires bucket_id" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        std::string bucket_id = argv[2];
        std::string data_directory = "./test_data";
        if (argc > 3) {
            data_directory = argv[3];
        }
        
        DumpPrefixInfo(bucket_id, data_directory);
        return 0;
    }
    
    // Handle --dump-chunk-separators
    if (mode == "--dump-chunk-separators") {
        if (argc < 4) {
            std::cerr << "Error: --dump-chunk-separators requires bucket_id and chunk_index" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        
        std::string bucket_id = argv[2];
        size_t chunk_index = static_cast<size_t>(std::atoi(argv[3]));
        
        std::string data_directory = "./test_data";
        if (argc > 4) {
            data_directory = argv[4];
        }
        
        // Load bucket metadata
        axiom::BucketMetadata metadata;
        std::error_code error = metadata.load_from_disk(data_directory, bucket_id);
        if (error) {
            std::cerr << "Error: Failed to load bucket metadata: " << error.message() << std::endl;
            return 1;
        }
        
        // Print chunk separators
        metadata.print_chunk_separators(chunk_index);
        return 0;
    }
    
    // Handle --dump-bmeta
    if (mode == "--dump-bmeta") {
        if (argc < 3) {
            std::cerr << "Error: --dump-bmeta requires a file path" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        axiom::DumpBMeta(argv[2]);
        return 0;
    }
    
    // Handle --dump-vpmeta
    if (mode == "--dump-vpmeta") {
        if (argc < 3) {
            std::cerr << "Error: --dump-vpmeta requires a file path" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        axiom::DumpVPMeta(argv[2]);
        return 0;
    }
    
    // Handle --dump-plmeta
    if (mode == "--dump-plmeta") {
        if (argc < 3) {
            std::cerr << "Error: --dump-plmeta requires a file path" << std::endl;
            PrintUsage(argv[0]);
            return 1;
        }
        axiom::DumpPLMeta(argv[2]);
        return 0;
    }
    
    // Unknown mode
    std::cerr << "Error: Unknown mode '" << mode << "'" << std::endl;
    PrintUsage(argv[0]);
    return 1;
}
