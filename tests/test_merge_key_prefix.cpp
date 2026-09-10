#include "bucket_id_allocator.h"
#include "compaction.h"
#include "compaction_executor.h"
#include "flush.h"
#include "sorted_run_reader.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <unistd.h>

namespace {
using Bytes = std::vector<uint8_t>;
using Image = std::map<Bytes, Bytes>; // Independent standard byte-order oracle.

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<Bytes> Keys() {
    std::vector<Bytes> keys;
    // Nonempty short keys, embedded zero/high bytes, zero-padded-prefix ties,
    // and long equal first-eight-byte groups. Empty keys are covered by the
    // byte helper tests; the existing SST zero-length sentinel is unchanged.
    for (size_t length = 1; length <= 17; ++length) {
        keys.emplace_back(length, 0);
        keys.emplace_back(length, 0xff);
    }
    for (uint32_t i = 0; i < 2048; ++i) {
        Bytes key{static_cast<uint8_t>(i % 4u), 0x80, 0, 0xff, 3, 0, 7, 9};
        key.push_back(static_cast<uint8_t>(i >> 8u));
        key.push_back(static_cast<uint8_t>(i));
        if (i % 9u == 0) key.resize(81, static_cast<uint8_t>(i));
        keys.push_back(std::move(key));
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

Bytes Value(size_t key_index, uint8_t generation, uint8_t shard) {
    // Reader view refresh must also work across refills/oversized records.
    Bytes value(key_index % 257u == 0 ? 70000u :
                key_index % 31u == 0 ? 9000u : 72u,
                static_cast<uint8_t>(key_index));
    value[0] = generation;
    value[1] = shard;
    return value;
}

std::vector<std::string> Paths(const std::filesystem::path& directory,
                               const axiom::BucketMetadata& metadata) {
    std::vector<std::string> paths;
    for (uint64_t id : metadata.sstable_ids) {
        std::ostringstream path;
        path << directory.string() << '/' << metadata.bucket_id << '-'
             << std::hex << std::setfill('0') << std::setw(4) << id << ".sst";
        paths.push_back(path.str());
    }
    return paths;
}

void CheckImage(const std::filesystem::path& directory,
                const axiom::BucketMetadata& metadata, const Image& expected) {
    axiom::SortedRunReader reader;
    Require(reader.Open(Paths(directory, metadata),
        (directory / (metadata.bucket_id + ".vpmeta")).string(), false, 0, false),
        "cannot read merge-prefix image");
    Bytes key, value;
    for (const auto& [wanted_key, wanted_value] : expected)
        Require(reader.Next(key, value) && key == wanted_key && value == wanted_value,
                "cached cursor prefix changed key order, value, or duplicate recency");
    Require(!reader.Next(key, value), "cached cursor prefix emitted extra keys");
}

void CheckMerge(const std::filesystem::path& directory, size_t partitions) {
    std::filesystem::create_directory(directory);
    const auto keys = Keys();
    Image expected;
    std::vector<std::string> inputs;
    axiom::BucketIdAllocator allocator(directory.string(), 15);
    std::error_code error;
    for (uint8_t generation = 1; generation <= 4; ++generation) {
        std::vector<std::unique_ptr<axiom::Memtable>> owned;
        std::vector<axiom::Memtable*> shards;
        for (size_t i = 0; i < 5; ++i) {
            owned.push_back(std::make_unique<axiom::Memtable>(16u << 20, 128));
            shards.push_back(owned.back().get());
        }
        Image flushed;
        for (size_t i = keys.size(); i-- > 0;) {
            if (generation != 1 && i % generation != 0) continue;
            const uint8_t first = static_cast<uint8_t>(i % 4u);
            const uint8_t second = static_cast<uint8_t>((first + 1u) % 4u);
            const uint64_t sequence = uint64_t{generation} * 100000u + i * 8u;
            const auto value = Value(i, generation, first);
            Require(shards[first]->Put(keys[i].data(), keys[i].size(), value.data(), value.size(),
                                      sequence) == axiom::Memtable::PutResult::kInserted,
                    "prefix fixture first shard rejected key");
            uint8_t winner = first;
            if (i % 7u == 0) {
                const bool equal_sequence = i % 11u == 0;
                const auto duplicate = Value(i, generation, second);
                Require(shards[second]->Put(keys[i].data(), keys[i].size(),
                            duplicate.data(), duplicate.size(), sequence + !equal_sequence) ==
                            axiom::Memtable::PutResult::kInserted,
                        "prefix fixture duplicate shard rejected key");
                winner = equal_sequence ? std::min(first, second) : second;
            }
            flushed[keys[i]] = Value(i, generation, winner);
            expected[keys[i]] = flushed[keys[i]];
        }
        const std::string id = "bucket-" + std::to_string(generation - 1u);
        // The fifth shard remains empty; the other four exhaust at different
        // keys. Alternate aligned and straddling source page formats.
        const auto metadata = axiom::FlushMemtables(shards, id, directory.string(),
            16, 16, 3, nullptr, error, nullptr, generation % 2u != 0);
        Require(metadata.has_value() && !error, "prefix fixture flush failed");
        CheckImage(directory, *metadata, flushed);
        Require(allocator.RegisterCompactedRun(generation - 1u,
                    uint64_t{generation} * 100000u, uint64_t{generation} * 100000u + 99999u,
                    error) && !error,
                "prefix fixture source registration failed");
        inputs.push_back(id);
    }
    // Memory cursors start at each range's lower_bound rather than through
    // NextView. Duplicate sequence ties retain ascending cursor order.
    std::array<std::unique_ptr<axiom::Memtable>, 3> memory;
    axiom::CompactionMemtableInput memory_input;
    memory_input.min_seq = 500000;
    memory_input.max_seq = 599999;
    for (auto& table : memory) {
        table = std::make_unique<axiom::Memtable>(16u << 20, 128);
        memory_input.memtables.push_back(table.get());
    }
    for (size_t i = keys.size(); i-- > 0;) {
        if (i % 5u != 0) continue;
        for (uint8_t shard = 0; shard < 2; ++shard) {
            const auto value = Value(i, 5, shard);
            Require(memory[shard]->Put(keys[i].data(), keys[i].size(),
                        value.data(), value.size(), 500000u + i * 8u) ==
                        axiom::Memtable::PutResult::kInserted,
                    "prefix fixture memory input rejected key");
        }
        expected[keys[i]] = Value(i, 5, 0);
    }
    const std::vector<axiom::CompactionMemtableInput> memory_inputs{memory_input};
    axiom::CompactionExecutor executor(4, partitions);
    const auto result = axiom::CompactRuns(directory.string(), inputs, &allocator,
        16, 16, 3, true, nullptr, error, -1, 0, nullptr, -1, -1, nullptr,
        static_cast<int>(partitions), nullptr, std::nullopt, std::nullopt, nullptr,
        nullptr, 0, nullptr, nullptr, nullptr, &memory_inputs, nullptr,
        partitions == 1 ? nullptr : &executor);
    Require(result.has_value() && !error, "prefix fixture compaction failed");
    if (partitions > 1)
        Require(executor.GetStats().tasks > 1, "prefix fixture did not exercise range-bound seeks");
    CheckImage(directory, *result, expected);
}
} // namespace

int main() {
    char directory[] = "/tmp/axiom-merge-prefix-XXXXXX";
    Require(::mkdtemp(directory) != nullptr, "mkdtemp");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};
    try {
        CheckMerge(cleanup.path / "one-range", 1);
        CheckMerge(cleanup.path / "many-ranges", 8);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "cached merge prefixes preserve flush/compaction order, ties, refills and range bounds\n";
}
