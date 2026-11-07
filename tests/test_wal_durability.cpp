#include "axiom/db.h"
#include "database.h"
#include "storage_io.h"
#include "wal_frame.h"
#include "wal_write_pipeline.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace { thread_local bool fail_barrier = false; }
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);
extern "C" int __wrap_fsync(int fd) {
    if (fail_barrier) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fail_barrier) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}

namespace axiom {
struct WalDurabilityTestPeer {
    static void Hooks(DB& db, std::function<void()> before_sync, std::function<void()> before_coverage = {}) {
        db.SetWalDurabilityTestHooks(std::move(before_sync), std::move(before_coverage));
    }
    static void BeforeSync(Database& db, std::function<void()> hook) {
        db.wal_before_sync_test_hook_ = std::move(hook);
    }
    static uint64_t ActiveCallers(Database& db) {
        return db.caller_slack_.Sum().active;
    }
    static uint64_t LoggedLast(Database& db) {
        std::lock_guard<std::mutex> lock(db.wal_mutex_);
        return db.wal_->GetSequenceNumberRange().second;
    }
    static bool DrainedCoversEnqueued(Database& db) {
        std::lock_guard<std::mutex> lock(db.wal_mutex_);
        return db.wal_drained_before_ ==
            db.wal_ring_enq_.position.load(std::memory_order_acquire);
    }
};
}

namespace {
namespace fs = std::filesystem;
namespace frame = axiom::wal_frame;
using Bytes = std::vector<uint8_t>;
using namespace std::chrono_literals;
void Check(bool value, const char* message) {
    if (!value) {
        // Preserve the original failure even if cleanup subsequently blocks.
        std::cerr << "FAIL " << message << std::endl;
        throw std::runtime_error(message);
    }
}
void Ok(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
void Store(const fs::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Check(out.good(), "write test WAL");
}
void Append(Bytes& out, const axiom::WriteBatch& batch, uint64_t first) {
    const auto header = frame::Header(frame::kBatchMagic, batch.ByteSize(), first);
    out.insert(out.end(), header.begin(), header.end());
    const auto data = batch.Data();
    out.insert(out.end(), data.data(), data.data() + data.size());
    std::array<uint8_t, 8> checksum{};
    frame::Store64(checksum.data(), frame::Checksum(data.data(), data.size()));
    out.insert(out.end(), checksum.begin(), checksum.end());
}
void Codec(const fs::path& path) {
    Bytes bytes(frame::kPage, 0);
    const auto header = frame::Header(frame::kFileMagic, frame::kPage, 0);
    std::copy(header.begin(), header.end(), bytes.begin());
    axiom::WriteBatch first, second;
    Ok(first.Put("a", "one")); Ok(first.Put("b", "two"));
    Ok(second.Delete("a")); Ok(second.Put("c", "three"));
    Append(bytes, first, 0);
    bytes.resize((bytes.size() + frame::kPage - 1) / frame::kPage * frame::kPage, 0);
    const auto boundary = bytes.size();
    Append(bytes, second, 2);
    Store(path, bytes);
    for (const size_t length : {size_t(8), size_t(31), frame::kPage - 1}) {
        Store(path, Bytes(bytes.begin(), bytes.begin() + length));
        const auto torn = frame::Read(path.string(), 1u << 20);
        Check(torn.frames == 0 && torn.incomplete_tail, "incomplete new WAL header accepted a record");
    }
    Store(path, bytes);
    size_t callbacks = 0;
    auto result = frame::Read(path.string(), 1u << 20, [&](uint64_t seq, const axiom::WriteBatch& got) {
        const auto& expected = callbacks++ ? second : first;
        Check(seq == (callbacks - 1) * 2 && got.Data().view() == expected.Data().view(), "frame contents changed");
    });
    Check(callbacks == 2 && result.first == 0 && result.last == 3 && !result.incomplete_tail,
          "complete frame range");
    // Every truncated suffix of the unacknowledged frame leaves the preceding
    // page-aligned committed prefix intact and never publishes half a batch.
    for (size_t end = boundary + 1; end < bytes.size(); ++end) {
        Store(path, Bytes(bytes.begin(), bytes.begin() + end));
        result = frame::Read(path.string(), 1u << 20);
        Check(result.frames == 1 && result.last == 1 && result.incomplete_tail, "torn batch accepted");
    }
    const auto corrupt = [&](Bytes damaged, size_t limit) {
        Store(path, damaged);
        try { frame::Read(path.string(), limit); } catch (const std::system_error&) { return; }
        throw std::runtime_error("corrupt or oversized frame accepted");
    };
    auto damaged = bytes; damaged[boundary + frame::kHeader + 1] ^= 1; corrupt(damaged, 1u << 20);
    damaged = bytes; damaged[boundary + 16] ^= 1; corrupt(damaged, 1u << 20);
    corrupt(bytes, 1);
    Store(path, bytes);
    std::cout << "PASS frame checksums, bounded decoding and every truncated suffix\n";
}
// An fsync point pads the stream with zeros to the next 4 KiB boundary, so a
// frame may end 1..7 bytes before it. That short padding must read as padding:
// an 8-byte zero test spanning into the next page's frame magic reported a
// checksum failure, refusing recovery as corruption (relational_layer
// Recovery, 2026-11-03). A real frame never begins with a zero byte.
void SmallPagePadding(const fs::path& path) {
    for (size_t padding : {size_t(1), size_t(2), size_t(4), size_t(7), size_t(8), size_t(31), size_t(32)}) {
        Bytes bytes(frame::kPage, 0);
        const auto header = frame::Header(frame::kFileMagic, frame::kPage, 0);
        std::copy(header.begin(), header.end(), bytes.begin());
        axiom::WriteBatch first, second;
        // Size the first frame so it ends `padding` bytes before the page boundary.
        for (size_t value = 0;; ++value) {
            first.Clear(); Ok(first.Put("key", std::string(value, 'v')));
            const size_t frame_bytes = frame::kHeader + first.ByteSize() + frame::kTrailer;
            if (frame_bytes % frame::kPage == frame::kPage - padding) break;
            Check(value < 2 * frame::kPage, "cannot size padding fixture");
        }
        Ok(second.Put("next", "frame"));
        Append(bytes, first, 0);
        Check(bytes.size() % frame::kPage == frame::kPage - padding, "padding fixture geometry");
        bytes.resize(bytes.size() + padding, 0);
        Append(bytes, second, 1);
        Store(path, bytes);
        size_t frames = 0;
        const auto result = frame::Read(path.string(), 1u << 20, [&](uint64_t, const axiom::WriteBatch&) { ++frames; });
        Check(frames == 2 && result.frames == 2 && result.last == 1 && !result.incomplete_tail,
              "short page padding before a frame was not read as padding");
    }
    std::cout << "PASS zero padding of 1..32 bytes before a page boundary\n";
}
axiom::DatabaseConfig Config(const std::string& path, bool tiered = false) {
    // Small correctness settings; independent of representative benchmark settings.
    axiom::DatabaseConfig config;
    config.data_directory = path; config.record_format_version = axiom::kTypedRecordFormat;
    config.size_tiered = config.rolling_bottom = tiered;
    config.num_memtables = 2; config.adaptive_memtable_shards = false;
    config.max_memtable_size = config.max_adaptive_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.num_flush_threads = config.num_flush_sort_threads = config.num_compaction_threads = 2;
    config.merge_partitions = 2; config.k_l0 = config.k_general = 2;
    config.trlmap_bit_space_power = 12; config.malloc_trim_interval_ms = 0;
    return config;
}
void Group(const fs::path& path, bool pool, bool rotate = false, bool crash = false,
           bool tiered = false, bool full_blocks = false) {
    auto config = Config(path.string(), tiered);
    const std::string value = full_blocks
        ? std::string(axiom::WalWritePipeline::kBlock / 2, 'v') : "value";
    axiom::WriteBatch shape; Ok(shape.Put("key-0", value));
    const size_t frame_bytes = frame::kHeader + shape.ByteSize() + frame::kTrailer;
    if (pool) {
        fs::create_directories(path);
        const auto backing = (path / "pool").string();
        axiom::storage::CreatePrewrittenFile(backing, 128ull << 20);
        config.data_directory = (path / "logical").string();
        config.storage = {axiom::storage::Backend::PrewrittenFile, backing};
    }
    axiom::Database db(config);
    std::promise<void> entered, release, next_entered, next_release;
    auto released = release.get_future().share();
    auto next_released = next_release.get_future().share();
    std::atomic<unsigned> barriers{0};
    axiom::WalDurabilityTestPeer::BeforeSync(db, [&] {
        const auto barrier = barriers.fetch_add(1);
        if (barrier == 0) { entered.set_value(); released.wait(); }
        if (barrier == 1) { next_entered.set_value(); next_released.wait(); }
    });
    std::vector<std::future<axiom::Status>> commits;
    const auto start = [&](unsigned i) {
        commits.push_back(std::async(std::launch::async, [&, i] {
            axiom::WriteBatch batch;
            Ok(batch.Put("key-" + std::to_string(i), value));
            axiom::WriteOptions options; options.sync = true;
            return db.Write(options, batch);
        }));
    };
    start(0);
    // Release the blocked worker before any assertion can unwind futures.
    struct Release {
        std::promise<void>& first; std::promise<void>& second;
        bool first_done = false, second_done = false;
        ~Release() {
            if (!first_done) first.set_value();
            if (!second_done) second.set_value();
        }
    } release_guard{release, next_release};
    Check(entered.get_future().wait_for(5s) == std::future_status::ready, "no sync request");
    const auto completed = axiom::WAL::GetWritePipelineTotals().completed_blocks;
    start(1);
    const auto submitted_deadline = std::chrono::steady_clock::now() + 5s;
    while ((db.GetWalSyncTotals().requests < 2 ||
            (pool && axiom::WAL::GetWritePipelineTotals().completed_blocks == completed)) &&
           std::chrono::steady_clock::now() < submitted_deadline)
        std::this_thread::yield();
    Check(db.GetWalSyncTotals().requests == 2,
          "active barrier prevented the next partial WAL block from being submitted");
    Check(!pool || axiom::WAL::GetWritePipelineTotals().completed_blocks > completed,
          "next WAL data write did not complete independently of the active barrier");
    const auto completed_after_second = axiom::WAL::GetWritePipelineTotals().completed_blocks;
    if (rotate) db.ForceFlush();
    for (unsigned i = 2; i != 8; ++i) {
        start(i);
        if (rotate && i == 4) {
            const auto rotation_deadline = std::chrono::steady_clock::now() + 5s;
            while (axiom::WalDurabilityTestPeer::LoggedLast(db) < i &&
                   std::chrono::steady_clock::now() < rotation_deadline)
                std::this_thread::yield();
            Check(axiom::WalDurabilityTestPeer::LoggedLast(db) == i,
                  "later writes did not reach the second WAL file");
            db.ForceFlush();
        }
    }
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (axiom::WalDurabilityTestPeer::LoggedLast(db) < 7 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    Check(axiom::WalDurabilityTestPeer::LoggedLast(db) == 7, "blocked sync serialized later WAL appends");
    // Sequence allocation and publication can finish in different orders.
    // Wait for every writer to publish before freezing the enqueued prefix;
    // observing the largest sequence alone does not establish that fact.
    const auto visible = [&] {
        for (unsigned i = 0; i != commits.size(); ++i) {
            const auto key = "key-" + std::to_string(i);
            std::vector<uint8_t> got; std::error_code error;
            const bool found = db.Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), got, error);
            Check(!error, "live read failed while sync was held");
            if (!found) return false;
            Check(std::string(got.begin(), got.end()) == value, "published group value changed");
        }
        return true;
    };
    const auto visible_deadline = std::chrono::steady_clock::now() + 5s;
    while (!visible() && std::chrono::steady_clock::now() < visible_deadline)
        std::this_thread::yield();
    Check(visible(), "blocked sync serialized a writer's publication");
    const auto serialized_deadline = std::chrono::steady_clock::now() + 5s;
    while (!axiom::WalDurabilityTestPeer::DrainedCoversEnqueued(db) &&
           std::chrono::steady_clock::now() < serialized_deadline)
        std::this_thread::yield();
    Check(axiom::WalDurabilityTestPeer::DrainedCoversEnqueued(db),
          "blocked sync serialized later complete frames");
    if (pool && !rotate) {
        // A full packing buffer must still reach the device while the active
        // barrier is held. Short tails need not create padded device writes
        // for every arrival: they must join the next barrier when claimed.
        const uint64_t full_submissions = (commits.size() - 2) * frame_bytes /
                                          axiom::WalWritePipeline::kBlock;
        const auto data_deadline = std::chrono::steady_clock::now() + 5s;
        auto totals = axiom::WAL::GetWritePipelineTotals();
        while ((totals.completed_blocks < completed_after_second + full_submissions ||
                totals.completed_blocks != totals.submitted_blocks) &&
               std::chrono::steady_clock::now() < data_deadline) {
            std::this_thread::yield();
            totals = axiom::WAL::GetWritePipelineTotals();
        }
        Check(totals.completed_blocks >= completed_after_second + full_submissions &&
              totals.completed_blocks == totals.submitted_blocks,
              "full WAL blocks did not complete independently of the active barrier");
        Check(totals.completed_blocks == completed_after_second + full_submissions,
              "pending short tails created extra padded WAL submissions");
    }
    Check(db.GetWalSyncTotals().requests == 2,
          "later writes created an extra barrier instead of extending pending work");
    for (unsigned i = 0; i != commits.size(); ++i) {
        const auto key = "key-" + std::to_string(i);
        std::vector<uint8_t> got; std::error_code error;
        Check(db.Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), got, error) && !error,
              "blocked sync serialized publication");
        Check(commits[i].wait_for(0s) != std::future_status::ready, "acknowledgement preceded disk barrier");
    }
    const auto accounting_deadline = std::chrono::steady_clock::now() + 5s;
    while (axiom::WalDurabilityTestPeer::ActiveCallers(db) != commits.size() &&
           std::chrono::steady_clock::now() < accounting_deadline)
        std::this_thread::yield();
    Check(axiom::WalDurabilityTestPeer::ActiveCallers(db) == commits.size(),
          "durability waiters were reported as idle clients");
    release.set_value(); release_guard.first_done = true;
    Check(next_entered.get_future().wait_for(5s) == std::future_status::ready,
          "prepared barrier did not execute");
    Check(commits[0].wait_for(5s) == std::future_status::ready,
          "first commit waited for a later barrier");
    for (unsigned i = 1; i != commits.size(); ++i)
        Check(commits[i].wait_for(0s) != std::future_status::ready,
              "first barrier acknowledged the later group's prefix");
    next_release.set_value(); release_guard.second_done = true;
    for (auto& commit : commits) {
        Check(commit.wait_for(5s) == std::future_status::ready,
              "late partial frames did not finish in the prepared barrier");
        Ok(commit.get());
    }
    const auto totals = db.GetWalSyncTotals();
    Check(totals.errors == 0 && totals.requests == 2,
          "coalesced writes needed a third barrier or failed");
    if (rotate) Check(db.GetWalDrainTotals().rotations >= 2, "rotation coverage case did not rotate WAL files");
    if (crash) ::_exit(0); // verify acknowledged data through replay, without shutdown
    db.Shutdown();
    std::cout << "PASS bounded pending WAL submissions, independent full blocks and ordered acknowledgement pool="
              << pool << " full_blocks=" << full_blocks << '\n';
}
void CoalescedCrash(const fs::path& path, bool pool, bool tiered = false) {
    std::cout.flush();
    const pid_t child = ::fork();
    Check(child >= 0, "fork coalesced rotation crash");
    if (child == 0) {
        try { Group(path, pool, true, true, tiered); ::_exit(3); }
        catch (const std::exception& error) { std::cerr << error.what() << std::endl; ::_exit(2); }
    }
    int status;
    Check(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "coalesced rotation child did not acknowledge successfully");
    auto config = Config(pool ? (path / "logical").string() : path.string(), tiered);
    if (pool) config.storage = {axiom::storage::Backend::PrewrittenFile, (path / "pool").string()};
    axiom::Database db(config);
    for (unsigned i = 0; i != 8; ++i) {
        std::vector<uint8_t> got;
        Ok(db.Get({}, "key-" + std::to_string(i), &got));
        Check(std::string(got.begin(), got.end()) == "value", "coalesced acknowledgement lost data after rotation/crash");
    }
    db.Shutdown();
    std::cout << "PASS coalesced WAL prefixes survive two rotations and abrupt exit pool="
              << pool << " tiered=" << tiered << '\n';
}
axiom::Options Options() {
    axiom::Options options;
    options.memory_budget_bytes = 8u << 20; options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    return options;
}
void TransactionGroup(const fs::path& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path.string(), &db));
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    std::atomic<bool> once{true};
    axiom::WalDurabilityTestPeer::Hooks(*db, [&] {
        if (once.exchange(false)) { entered.set_value(); released.wait(); }
    });
    const auto commit = [&](const char* value) {
        axiom::WriteOptions writes; writes.sync = true;
        std::unique_ptr<axiom::Transaction> tx; Ok(db->BeginTransaction(writes, {}, &tx));
        if (value) Ok(tx->Put("dependency", value));
        else { std::vector<uint8_t> got; Ok(tx->Get("dependency", &got)); }
        return tx->Commit();
    };
    std::vector<std::future<axiom::Status>> commits;
    commits.push_back(std::async(std::launch::async, [&] { return commit("first"); }));
    struct Release { std::promise<void>& promise; bool done = false;
        ~Release() { if (!done) promise.set_value(); }
    } release_guard{release};
    Check(entered.get_future().wait_for(5s) == std::future_status::ready, "transaction never requested sync");
    commits.push_back(std::async(std::launch::async, [&] { return commit("second"); }));
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    std::vector<uint8_t> got;
    do {
        Ok(db->Get({}, "dependency", &got));
        if (std::string(got.begin(), got.end()) == "second") break;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    Check(std::string(got.begin(), got.end()) == "second", "transaction held key ownership across sync");
    commits.push_back(std::async(std::launch::async, [&] { return commit(nullptr); }));
    for (auto& pending : commits)
        Check(pending.wait_for(20ms) != std::future_status::ready, "dependent transaction acknowledged before sync");
    release.set_value(); release_guard.done = true;
    for (auto& pending : commits) Ok(pending.get());
    Ok(db->Close());
    std::cout << "PASS transaction key ownership released before sync and read dependency made durable\n";
}
void SyncFailure(const fs::path& path, bool pool) {
    auto config = Config(path.string());
    if (pool) {
        fs::create_directories(path);
        const auto backing = (path / "pool").string();
        axiom::storage::CreatePrewrittenFile(backing, 128ull << 20);
        config.data_directory = (path / "logical").string();
        config.storage = {axiom::storage::Backend::PrewrittenFile, backing};
    }
    axiom::Database db(config);
    axiom::WalDurabilityTestPeer::BeforeSync(db, [] { fail_barrier = true; });
    axiom::WriteBatch batch; Ok(batch.Put("failure", "uncertain"));
    axiom::WriteOptions writes; writes.sync = true;
    Check(db.Write(writes, batch).IsIOError(), "failed barrier acknowledged a transaction");
    Check(db.Write({}, batch).IsIOError(), "WAL error was not sticky for later writes");
    axiom::WriteBatch empty;
    Check(db.Write(writes, empty).IsIOError(), "empty sync transaction hid previous WAL failure");
    bool close_failed = false;
    try { db.Shutdown(); } catch (const std::system_error& error) { close_failed = error.code().value() == EIO; }
    Check(close_failed, "failed WAL barrier became a successful shutdown");
    std::cout << "PASS failed barrier returns error and never acknowledges success pool=" << pool << '\n';
}
class AppendMerge final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "wal-durability.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice old, axiom::Slice operand, Bytes* out) const override {
        out->insert(out->end(), old.data(), old.data() + old.size());
        out->insert(out->end(), operand.data(), operand.data() + operand.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* old, axiom::Slice operand, Bytes* out) const override {
        return PartialMerge(key, old ? *old : axiom::Slice{}, operand, out);
    }
};
void FlushCrash(const fs::path& path) {
    auto options = Options(); options.merge_operators.emplace("default", std::make_shared<AppendMerge>());
    std::cout.flush();
    const pid_t child = ::fork(); Check(child >= 0, "fork flush crash");
    if (child == 0) {
        try {
            std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path.string(), &db));
            axiom::WriteOptions writes; writes.sync = true;
            Ok(db->Put(writes, "merge", "base"));
            Ok(db->Merge(writes, "merge", "A"));
            Ok(db->Merge(writes, "merge", "B"));
            axiom::WriteBatch batch;
            Ok(batch.Put("deleted", "old")); Ok(batch.Delete("deleted"));
            Ok(batch.Put("range-x", "old")); Ok(batch.DeleteRange("range-", "range-z"));
            Ok(batch.Put("range-x", "replacement")); Ok(db->Write(writes, batch));
            // SST publication is complete, but its WAL coverage proof is not.
            axiom::WalDurabilityTestPeer::Hooks(*db, {}, [] { ::_exit(77); });
            Ok(db->Flush()); ::_exit(3);
        } catch (const std::exception& error) { std::cerr << error.what() << std::endl; ::_exit(2); }
    }
    int status; Check(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 77,
                      "did not crash between SST publication and WAL coverage");
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path.string(), &db));
    std::vector<uint8_t> got;
    Ok(db->Get({}, "merge", &got));
    Check(std::string(got.begin(), got.end()) == "baseAB", "replay applied persisted merge twice");
    Check(db->Get({}, "deleted", &got).IsNotFound(), "replay resurrected deleted value");
    Ok(db->Get({}, "range-x", &got));
    Check(std::string(got.begin(), got.end()) == "replacement", "replay changed ordered range batch");
    Ok(db->Close());
    std::cout << "PASS crash between SST and coverage preserves merge/delete/range semantics\n";
}
void Crash(const fs::path& root, bool pool) {
    fs::create_directories(root);
    const auto path = (root / "logical").string();
    axiom::storage::Options storage;
    if (pool) {
        const auto backing = (root / "pool").string();
        axiom::storage::CreatePrewrittenFile(backing, 256ull << 20);
        storage = {axiom::storage::Backend::PrewrittenFile, backing};
    }
    // Repeated abrupt exits also exercise replay of a database that has itself
    // completed recovery. No destructors or clean shutdown run in the child.
    for (unsigned round = 0; round != 2; ++round) {
        std::cout.flush();
        const pid_t child = ::fork(); Check(child >= 0, "fork");
        if (child == 0) {
            try {
                axiom::storage::Mount mount(path, storage);
                std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
                // An empty flush must not unlink the still-open WAL that the
                // next acknowledged transaction will append to.
                Ok(db->Flush());
                for (unsigned i = 0; i != 160; ++i) {
                    axiom::WriteOptions writes; writes.sync = true;
                    std::unique_ptr<axiom::Transaction> tx;
                    Ok(db->BeginTransaction(writes, {}, &tx));
                    const auto key = std::to_string(round * 160 + i);
                    Ok(tx->Put("a-" + key, std::string(2048, 'a')));
                    Ok(tx->Put("b-" + key, std::string(2048, 'b')));
                    Ok(tx->Put("latest", key));
                    Ok(tx->Commit());
                }
                ::_exit(0);
            } catch (const std::exception& error) {
                std::cerr << "child: " << error.what() << std::endl; ::_exit(2);
            }
        }
        int status; Check(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                          "child failed before acknowledged commits");
        axiom::storage::Mount mount(path, storage);
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
        for (unsigned i = 0; i != (round + 1) * 160; ++i) {
            for (const char prefix : {'a', 'b'}) {
                std::vector<uint8_t> got;
                Ok(db->Get({}, std::string(1, prefix) + '-' + std::to_string(i), &got));
                Check(std::string(got.begin(), got.end()) == std::string(2048, prefix), "acknowledged write lost on crash");
            }
        }
        std::vector<uint8_t> latest; Ok(db->Get({}, "latest", &latest));
        Check(std::string(latest.begin(), latest.end()) == std::to_string((round + 1) * 160 - 1), "replay changed version order");
        Ok(db->Close());
    }
    std::cout << "PASS repeated crash recovery across transaction WAL rotation pool=" << pool << '\n';
}
void LargeFrame(const fs::path& root) {
    fs::create_directories(root);
    const auto backing = (root / "pool").string();
    axiom::storage::CreatePrewrittenFile(backing, 256ull << 20);
    auto config = Config((root / "logical").string());
    config.storage = {axiom::storage::Backend::PrewrittenFile, backing};
    config.max_memtable_size = config.max_adaptive_memtable_size = 16u << 20;
    config.memtable_pipeline_budget_bytes = 128u << 20;
    std::cout.flush();
    const pid_t child = ::fork(); Check(child >= 0, "large frame fork");
    if (child == 0) {
        try {
            axiom::Database db(config);
            axiom::WriteBatch batch;
            for (unsigned i = 0; i != 40000; ++i)
                Ok(batch.Put("batch-" + std::to_string(i), std::string(256, char(i % 251))));
            axiom::WriteOptions writes; writes.sync = true;
            Ok(db.Write(writes, batch));
            // Scalar writes larger than one cell must also participate in the
            // durability prefix used by a subsequent empty/read-only commit.
            Ok(db.Put({}, "large-scalar", std::string(4096, 's')));
            axiom::WriteBatch empty; Ok(db.Write(writes, empty));
            ::_exit(0);
        } catch (const std::exception& error) { std::cerr << error.what() << std::endl; ::_exit(2); }
    }
    int status; Check(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                      "large frame did not finish through bounded ring");
    axiom::Database db(config);
    for (unsigned i = 0; i != 40000; ++i) {
        std::vector<uint8_t> got; Ok(db.Get({}, "batch-" + std::to_string(i), &got));
        Check(std::string(got.begin(), got.end()) == std::string(256, char(i % 251)), "large frame lost data");
    }
    std::vector<uint8_t> got; Ok(db.Get({}, "large-scalar", &got));
    Check(std::string(got.begin(), got.end()) == std::string(4096, 's'), "large scalar escaped sync boundary");
    db.Shutdown();
    std::cout << "PASS transaction larger than WAL ring and scalar sync dependency after crash\n";
}
}

int main() {
    const auto root = fs::temp_directory_path() / ("axiom-wal-durability-" + std::to_string(::getpid()));
    try {
        fs::create_directories(root);
        Codec(root / "codec.wal");
        SmallPagePadding(root / "small-padding.wal");
        Group(root / "group-directory", false);
        Group(root / "group-pool", true);
        Group(root / "group-pool-full-blocks", true, false, false, false, true);
        CoalescedCrash(root / "coalesced-crash-directory", false);
        CoalescedCrash(root / "coalesced-crash-pool", true);
        CoalescedCrash(root / "coalesced-crash-tiered-directory", false, true);
        CoalescedCrash(root / "coalesced-crash-tiered-pool", true, true);
        TransactionGroup(root / "transaction-group");
        SyncFailure(root / "sync-failure", false);
        SyncFailure(root / "sync-failure-pool", true);
        FlushCrash(root / "flush-crash");
        Crash(root / "crash-directory", false);
        Crash(root / "crash-pool", true);
        LargeFrame(root / "large-frame");
        fs::remove_all(root);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
