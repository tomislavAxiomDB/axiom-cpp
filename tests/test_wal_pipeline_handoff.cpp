// WAL rotation without a drainer stall.
//
// Part A (WAL level, pool backend): entries appended through the drainer path
// to WAL a; a group-sync barrier hands a completion mark to a waiter instead
// of draining the pipeline (and publishes the staged tail only when no block
// is in flight); a's pipeline is released to WAL b WITHOUT draining -- a's
// footer joins the stream, its unwritten stage bytes go out as a final short
// block, and its blocks may still be in flight -- and b adopts it at its
// first flush (no new buffers, no new threads); a is then closed detached
// (wait for its blocks, fsync) while b keeps writing. b is released to c the
// same way and its complete file (footer included) must appear once the
// shared pipeline drains, BEFORE b is closed. All files must carry correct
// sequence ranges, footers must sit exactly at the end of the data, and the
// pipeline totals must show one set of buffers for the whole exercise.
//
// Part B (Database level, pool backend): small memtables force dozens of
// rotations under four concurrent writers; every rotated WAL must be retired
// by the helper, WAL removal must have waited for retirement, and a fresh
// Database must recover every key.
#include "database.h"
#include "wal.h"
#include "wal_write_pipeline.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace io = axiom::storage;
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::string("check failed: ") + #x + " line " + std::to_string(__LINE__)); } while (0)

namespace {
std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) { bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value); value >>= 8; }
    return bytes;
}
uint64_t FileSize(const std::string& path) {
    struct stat st{};
    const int fd = io::open(path.c_str(), O_RDONLY, 0644);
    CHECK(fd >= 0);
    CHECK(io::fstat(fd, &st) == 0);
    io::close(fd);
    return static_cast<uint64_t>(st.st_size);
}

void PartA(const fs::path& temp) {
    const std::string backing = (temp / "pool").string(), root = (temp / "logical").string();
    io::CreatePrewrittenFile(backing, 64ull << 20);
    const io::Options options{io::Backend::PrewrittenFile, backing};
    io::Mount mount(root, options);
    axiom::WALConfig cfg;
    cfg.max_bytes_threshold = 64u << 10;
    cfg.max_entries_threshold = 1000000;
    cfg.num_memtables = 4;
    const std::string path_a = root + "/wal-a.wal", path_b = root + "/wal-b.wal";
    std::vector<uint8_t> value(200, 0x5a);
    const auto before = axiom::WAL::GetWritePipelineTotals();

    auto a = std::make_unique<axiom::WAL>([&] { auto c = cfg; c.wal_file_path = path_a; return c; }());
    uint64_t seq = 1;
    {
        auto batch = a->BeginBatch();
        for (int i = 0; i < 3000; ++i, ++seq) {   // ~600 KiB: several 64 KiB blocks in flight
            const auto key = Encode(seq);
            CHECK(!a->AppendRawBatched(key.data(), key.size(), value.data(), value.size(), seq));
        }
    }
    // Barrier: publish tail, take a mark, wait for pre-mark blocks elsewhere, fsync a dup fd.
    uint64_t mark = 0;
    CHECK(!a->PublishForBarrier(&mark));
    CHECK(a->Pipeline() != nullptr);
    CHECK(mark > 0);
    std::atomic<bool> barrier_done{false};
    const int dup_fd = a->DuplicateFileDescriptorNoDrain();
    CHECK(dup_fd >= 0);
    std::thread barrier([&] {
        CHECK(!a->Pipeline()->WaitCompleted(mark));
        CHECK(io::fsync(dup_fd) == 0);
        io::close(dup_fd);
        barrier_done.store(true);
    });
    // The drainer keeps appending while the barrier waits.
    {
        auto batch = a->BeginBatch();
        for (int i = 0; i < 1000; ++i, ++seq) {
            const auto key = Encode(seq);
            CHECK(!a->AppendRawBatched(key.data(), key.size(), value.data(), value.size(), seq));
        }
    }
    barrier.join();
    CHECK(barrier_done.load());
    // More entries right before the rotation so blocks are (very likely) still
    // in flight and the stage holds an unwritten partial block at release time.
    {
        auto batch = a->BeginBatch();
        for (int i = 0; i < 1500; ++i, ++seq) {
            const auto key = Encode(seq);
            CHECK(!a->AppendRawBatched(key.data(), key.size(), value.data(), value.size(), seq));
        }
    }
    const uint64_t last_a = seq - 1;
    // The true end of a's data: everything serialized so far, pushed into the
    // pipeline (PublishForBarrier does that push) whether written yet or not.
    CHECK(!a->PublishForBarrier(&mark));
    const uint64_t data_end_a = static_cast<uint64_t>(a->Pipeline()->EndOffset());
    const bool blocks_in_flight_at_release = a->Pipeline()->Outstanding() > 0;

    // Rotation: release a's pipeline to b without draining it.
    std::error_code release_error;
    auto spare = a->ReleasePipeline(&release_error);
    CHECK(!release_error);
    CHECK(spare != nullptr);
    CHECK(a->Pipeline() == nullptr);
    CHECK(spare->detached());
    auto b = std::make_unique<axiom::WAL>([&] { auto c = cfg; c.wal_file_path = path_b; return c; }());
    b->SetSparePipeline(std::move(spare));
    const uint64_t first_b = seq;
    {
        auto batch = b->BeginBatch();
        for (int i = 0; i < 2000; ++i, ++seq) {
            const auto key = Encode(seq);
            CHECK(!b->AppendRawBatched(key.data(), key.size(), value.data(), value.size(), seq));
        }
    }
    CHECK(b->Pipeline() != nullptr);   // adopted, not allocated
    CHECK(!b->Pipeline()->detached());
    // Retire a off the "drainer": wait for a's blocks, write the detached
    // tail, footer at the data end, fsync, close -- while b keeps writing.
    std::atomic<bool> b_writer_done{false};
    std::thread b_writer([&] {
        for (int round = 0; round < 4; ++round) {
            auto batch = b->BeginBatch();
            for (int i = 0; i < 500; ++i, ++seq) {
                const auto key = Encode(seq);
                CHECK(!b->AppendRawBatched(key.data(), key.size(), value.data(), value.size(), seq));
            }
        }
        b_writer_done.store(true);
    });
    CHECK(!a->Close());
    a.reset();
    b_writer.join();
    CHECK(b_writer_done.load());
    CHECK(FileSize(path_a) == data_end_a + 16);
    std::cout << "part A: data_end_a=" << data_end_a << " blocks_in_flight_at_release="
              << (blocks_in_flight_at_release ? "yes" : "no") << std::endl;
    const auto range_a = axiom::WAL::ReadSequenceNumberRange(path_a);
    CHECK(range_a.first == 1 && range_a.second == last_a);

    // b -> c: the released file's whole stream (tail + footer) travels through
    // the shared pipeline, so it is complete once that pipeline drains, before
    // b's Close() runs. A crash between rotation and retirement therefore
    // never leaves b's entries missing while c's are durable.
    const uint64_t last_b = seq - 1;
    CHECK(!b->PublishForBarrier(&mark));
    const uint64_t data_end_b = static_cast<uint64_t>(b->Pipeline()->EndOffset());
    auto spare_b = b->ReleasePipeline(&release_error);
    CHECK(!release_error);
    CHECK(spare_b != nullptr);
    const std::string path_c = root + "/wal-c.wal";
    auto c = std::make_unique<axiom::WAL>([&] { auto cc = cfg; cc.wal_file_path = path_c; return cc; }());
    c->SetSparePipeline(std::move(spare_b));
    const uint64_t first_c = seq;
    {
        auto batch = c->BeginBatch();
        for (int i = 0; i < 300; ++i, ++seq) {
            const auto key = Encode(seq);
            CHECK(!c->AppendRawBatched(key.data(), key.size(), value.data(), value.size(), seq));
        }
    }
    CHECK(c->Pipeline() != nullptr);
    CHECK(!c->Pipeline()->Drain());
    CHECK(FileSize(path_b) == data_end_b + 16);            // complete before b->Close()
    {
        const auto range = axiom::WAL::ReadSequenceNumberRange(path_b);
        CHECK(range.first == first_b && range.second == last_b);
    }
    CHECK(!b->Close());
    b.reset();
    CHECK(FileSize(path_b) == data_end_b + 16);            // Close() added nothing
    const auto range_b = axiom::WAL::ReadSequenceNumberRange(path_b);
    CHECK(range_b.first == first_b && range_b.second == last_b);
    CHECK(!c->Close());
    c.reset();
    const auto range_c = axiom::WAL::ReadSequenceNumberRange(path_c);
    CHECK(range_c.first == first_c && range_c.second == seq - 1);
    const auto after = axiom::WAL::GetWritePipelineTotals();
    CHECK(after.submitted_blocks == after.completed_blocks);
    CHECK(after.submitted_blocks > before.submitted_blocks);
    CHECK(after.errors == before.errors);
    CHECK(after.live_buffer_bytes == 0);
    CHECK(after.peak_buffer_bytes == 327680);   // exactly one pipeline's buffers, ever
    std::cout << "part A: barrier mark " << mark << ", a=[1," << last_a << "] b=[" << first_b << "," << (seq - 1) << "]\n";
}

void PartB(const fs::path& data_dir) {
    axiom::DatabaseConfig config;
    fs::create_directories(data_dir);
    const auto backing = (data_dir / "pool.bin").string();
    io::CreatePrewrittenFile(backing, 256ull << 20);
    config.data_directory = (data_dir / "logical").string();
    config.storage = {io::Backend::PrewrittenFile, backing};
    config.size_tiered = true;
    config.k_l0 = 128;
    config.num_memtables = 4;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 512u << 10;           // small sets: many rotations
    config.memtable_expected_entry_bytes = 64;
    config.memtable_pipeline_budget_bytes = 16u << 20;
    config.max_immutable_memtable_sets = 4;
    config.num_flush_threads = 2;
    config.num_flush_sort_threads = 2;
    config.num_compaction_threads = 1;
    config.merge_partitions = 1;
    config.malloc_trim_interval_ms = 0;
    constexpr size_t kWriters = 4, kKeysPerWriter = 2048, kWritesPerWriter = 250000;
    std::vector<std::array<uint8_t, 32>> expected(kWriters * kKeysPerWriter);
    axiom::Database::WalDrainTotals drain;
    {
        axiom::Database db(config);
        std::atomic<bool> failed{false};
        std::vector<std::thread> writers;
        for (size_t w = 0; w < kWriters; ++w) {
            writers.emplace_back([&, w] {
                for (size_t i = 0; i < kWritesPerWriter; ++i) {
                    const size_t index = w * kKeysPerWriter + i % kKeysPerWriter;
                    const auto key = Encode(index);
                    std::array<uint8_t, 32> v{};
                    const auto version = Encode((static_cast<uint64_t>(w) << 56) | (i + 1));
                    std::copy(version.begin(), version.end(), v.begin());
                    std::copy(key.begin(), key.end(), v.begin() + 8);
                    std::fill(v.begin() + 16, v.end(), static_cast<uint8_t>(i ^ w));
                    if (db.Put(key.data(), key.size(), v.data(), v.size())) { failed.store(true); return; }
                    expected[index] = v;
                }
            });
        }
        for (auto& t : writers) t.join();
        CHECK(!failed.load());
        db.Shutdown();
        drain = db.GetWalDrainTotals();
        const auto sync = db.GetWalSyncTotals();
        CHECK(sync.requests == sync.completions && sync.errors == 0 && !sync.busy);
    }
    CHECK(drain.rotations >= 8);
    CHECK(drain.retired == drain.rotations);
    CHECK(drain.retire_max_depth >= 1);
    // Every WAL file still present carries a valid header/footer range.
    {
        io::Mount mount(config.data_directory, io::Options{io::Backend::PrewrittenFile, backing});
        size_t wal_files = 0;
        for (const auto& entry : io::fs::directory_iterator(config.data_directory)) {
            const std::string name = entry.path().filename().string();
            if (name.rfind("wal-", 0) != 0) continue;
            ++wal_files;
            const auto range = axiom::WAL::ReadSequenceNumberRange(entry.path().string());
            CHECK(range.second >= range.first);
        }
        std::cout << "part B: rotations=" << drain.rotations << " retired=" << drain.retired
                  << " rotate_ms=" << drain.rotate_ns / 1e6 << " retire_ms=" << drain.retire_ns / 1e6
                  << " max_depth=" << drain.retire_max_depth << " wal_files_left=" << wal_files << '\n';
    }
    {
        axiom::Database reopened(config);
        for (size_t i = 0; i < expected.size(); ++i) {
            const auto key = Encode(i);
            std::vector<uint8_t> actual; std::error_code ge;
            CHECK(reopened.Get(key.data(), key.size(), actual, ge) && !ge);
            CHECK(actual.size() == expected[i].size() && std::memcmp(actual.data(), expected[i].data(), actual.size()) == 0);
        }
        reopened.Shutdown();
    }
}
}  // namespace

int main() {
    ::setenv("AXIOM_WAL_FSYNC_MS", "1", 1);
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    const fs::path base = fs::temp_directory_path() / ("axiom-wal-handoff-" + std::to_string(::getpid()));
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } cleanup{base};
    std::error_code ec; fs::remove_all(base, ec); fs::create_directories(base / "a"); fs::create_directories(base / "b");
    try {
        PartA(base / "a");
        PartB(base / "b");
    } catch (const std::exception& e) {
        std::cerr << "wal pipeline handoff test failed: " << e.what() << '\n';
        return 1;
    }
    std::cout << "wal pipeline handoff test passed\n";
    return 0;
}
