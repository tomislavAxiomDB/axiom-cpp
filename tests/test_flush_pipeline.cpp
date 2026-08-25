#include "flush.h"
#include "flush_sort_executor.h"
#include "sorted_run_reader.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

constexpr size_t kShards = 32;
constexpr size_t kKeys = 4096;
constexpr size_t kWinningShard = kShards - 1;

std::array<uint8_t, 8> KeyFor(size_t index) {
    std::array<uint8_t, 8> key{};
    uint64_t value = index;
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - 1 - i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8;
    }
    return key;
}

std::vector<uint8_t> ValueFor(size_t index, size_t shard) {
    const size_t size = (index % 1024 == 0) ? 9000 : 97;
    std::vector<uint8_t> value(size, static_cast<uint8_t>(shard));
    const auto encoded_index = KeyFor(index);
    std::copy(encoded_index.begin(), encoded_index.end(), value.begin());
    value[8] = static_cast<uint8_t>(shard);
    return value;
}

std::string SstablePath(const std::filesystem::path& directory,
                        uint64_t sstable_id) {
    std::ostringstream path;
    path << (directory / "bucket-0").string() << '-' << std::hex
         << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    return path.str();
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-flush-pipeline-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{data_dir};

    std::error_code error;
    std::filesystem::remove_all(data_dir, error);
    if (!std::filesystem::create_directories(data_dir, error) || error) {
        std::cerr << "cannot create test directory: " << error.message() << '\n';
        return 1;
    }

    std::vector<std::unique_ptr<axiom::Memtable>> owned_memtables;
    std::vector<axiom::Memtable*> memtables;
    owned_memtables.reserve(kShards);
    memtables.reserve(kShards);
    for (size_t shard = 0; shard < kShards; ++shard) {
        owned_memtables.push_back(
            std::make_unique<axiom::Memtable>(1u << 20, 96));
        memtables.push_back(owned_memtables.back().get());
    }

    // Descending insertion ensures SnapshotSorted must genuinely sort. Every
    // shard owns every key, so the merge must also select the highest sequence
    // rather than whichever shard first wins the key comparison.
    for (size_t shard = 0; shard < kShards; ++shard) {
        for (size_t index = kKeys; index-- > 0;) {
            const auto key = KeyFor(index);
            const std::vector<uint8_t> value = ValueFor(index, shard);
            const uint64_t sequence = index * kShards + shard + 1;
            if (memtables[shard]->Put(key.data(), key.size(), value.data(),
                                      value.size(), sequence) !=
                axiom::Memtable::PutResult::kInserted) {
                std::cerr << "memtable rejected key=" << index
                          << " shard=" << shard << '\n';
                return 1;
            }
        }
    }

    axiom::FlushSortExecutor sort_executor(4);
    std::atomic<size_t> sort_failures{0};
    std::vector<std::thread> concurrent_callers;
    for (size_t caller = 0; caller < 3; ++caller) {
        concurrent_callers.emplace_back([&] {
            try {
                const std::vector<axiom::MemtableSnapshot> snapshots =
                    sort_executor.BuildSortedSnapshots(memtables);
                size_t records = 0;
                for (const auto& snapshot : snapshots) records += snapshot.size();
                if (records != kShards * kKeys) {
                    sort_failures.fetch_add(1, std::memory_order_relaxed);
                }
            } catch (...) {
                sort_failures.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (std::thread& caller : concurrent_callers) caller.join();
    if (sort_failures.load(std::memory_order_relaxed) != 0) {
        std::cerr << "concurrent snapshot sorting failed\n";
        return 1;
    }

    axiom::FlushSortExecutor inline_sort_executor(1);
    const std::vector<axiom::Memtable*> one_memtable{memtables.front()};
    const std::vector<axiom::MemtableSnapshot> inline_snapshots =
        inline_sort_executor.BuildSortedSnapshots(one_memtable);
    if (inline_snapshots.size() != 1 ||
        inline_snapshots.front().size() != kKeys) {
        std::cerr << "inline snapshot sorting failed\n";
        return 1;
    }
    for (const axiom::MemtableRecord& record : inline_snapshots.front()) {
        if (record.hash() != axiom::MemSpanHash{}(record.key())) {
            std::cerr << "snapshot did not preserve the stored key hash\n";
            return 1;
        }
    }

    std::optional<axiom::BucketMetadata> metadata = axiom::FlushMemtables(
        memtables, "bucket-0", data_dir.string(), 16, 16, 3, nullptr, error,
        &sort_executor, true);
    if (!metadata || error) {
        std::cerr << "FlushMemtables failed: " << error.message() << '\n';
        return 1;
    }
    if (metadata->chunks.size() < 2 ||
        metadata->chunk_separators.size() + 1 != metadata->chunks.size()) {
        std::cerr << "invalid chunk topology: chunks=" << metadata->chunks.size()
                  << " inter_chunk_separators="
                  << metadata->chunk_separators.size() << '\n';
        return 1;
    }
    if (axiom::RestartFenceEnabled()) {
        size_t restart_chunks = 0;
        for (size_t i = 0; i < metadata->chunks.size(); ++i) {
            const auto& chunk = metadata->chunks[i];
            if (!axiom::IsRestartFenceBlob(chunk.compressed_data)) {
                std::cerr << "restart-mode flush emitted a legacy chunk\n";
                return 1;
            }
            ++restart_chunks;
            if (metadata->dump_chunk_separators(i).size() !=
                chunk.num_separators) {
                std::cerr << "flagged flush emitted an undecodable restart chunk\n";
                return 1;
            }
        }
        if (restart_chunks != metadata->chunks.size()) {
            std::cerr << "restart-mode flush did not encode every chunk as restart\n";
            return 1;
        }
    }

    std::vector<std::string> sstable_paths;
    sstable_paths.reserve(metadata->sstable_ids.size());
    for (uint64_t id : metadata->sstable_ids) {
        sstable_paths.push_back(SstablePath(data_dir, id));
    }

    axiom::SortedRunReader reader;
    if (!reader.Open(sstable_paths, (data_dir / "bucket-0.vpmeta").string())) {
        std::cerr << "cannot reopen flushed run\n";
        return 1;
    }

    bool observed_page_spanning_value = false;
    std::vector<uint8_t> actual_key;
    std::vector<uint8_t> actual_value;
    for (size_t index = 0; index < kKeys; ++index) {
        if (!reader.Next(actual_key, actual_value)) {
            std::cerr << "run ended at key " << index << '\n';
            return 1;
        }
        const auto expected_key_array = KeyFor(index);
        const std::vector<uint8_t> expected_key(
            expected_key_array.begin(), expected_key_array.end());
        const std::vector<uint8_t> expected_value =
            ValueFor(index, kWinningShard);
        if (actual_key != expected_key || actual_value != expected_value) {
            std::cerr << "mismatch at key " << index << '\n';
            return 1;
        }
        // A value larger than one page necessarily exercises the writer's
        // cross-page slice loop. SortedRunReader's similarly named diagnostic
        // tracks its 1 MiB refill boundary, not physical page boundaries.
        observed_page_spanning_value |= actual_value.size() > 4094;
    }
    if (reader.Next(actual_key, actual_value)) {
        std::cerr << "run contains more than " << kKeys << " unique keys\n";
        return 1;
    }
    if (!observed_page_spanning_value) {
        std::cerr << "test did not exercise a page-spanning value\n";
        return 1;
    }

    // Cooperative compaction supplies read overlap with independent range
    // workers and disables each cursor's private prefetch thread. The stream
    // must remain byte-for-byte identical in that mode.
    reader.Close();
    if (!reader.Open(sstable_paths, (data_dir / "bucket-0.vpmeta").string(),
                     false, 0, false)) {
        std::cerr << "cannot reopen flushed run without prefetch\n";
        return 1;
    }
    for (size_t index = 0; index < kKeys; ++index) {
        if (!reader.Next(actual_key, actual_value)) {
            std::cerr << "non-prefetch run ended at key " << index << '\n';
            return 1;
        }
        const auto expected_key_array = KeyFor(index);
        const std::vector<uint8_t> expected_key(
            expected_key_array.begin(), expected_key_array.end());
        if (actual_key != expected_key ||
            actual_value != ValueFor(index, kWinningShard)) {
            std::cerr << "non-prefetch mismatch at key " << index << '\n';
            return 1;
        }
    }
    if (reader.Next(actual_key, actual_value)) {
        std::cerr << "non-prefetch run contains extra keys\n";
        return 1;
    }

    std::cout << "flush pipeline test passed: shards=" << kShards
              << " unique_keys=" << kKeys
              << " chunks=" << metadata->chunks.size() << '\n';
    return 0;
}
