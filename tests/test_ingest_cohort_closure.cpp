#include "axiom/sst_file_writer.h"
#include "bucket_id_allocator.h"
#include "column_family_registry.h"
#include "database.h"
#include "external_run.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct FlushOwnershipTestPeer {
    static bool HasImmutable(Database& db) {
        return db.immutable_memtable_sets_.load(std::memory_order_acquire) != 0;
    }
    static size_t Pending(Database& db) {
        std::lock_guard<std::mutex> lock(db.flush_queue_mutex_); return db.coflush_pending_.size();
    }
    static Status Ingest(Database& db, const std::string& source) {
        std::unique_ptr<PreparedExternalRun> prepared;
        auto status = db.PrepareExternalFile(source, 0, 0, &prepared);
        return status.ok() ? db.IngestExternalFile(*prepared) : status;
    }
};
}
namespace {
namespace fs = std::filesystem;
using namespace axiom;
using namespace std::chrono_literals;
void Require(bool condition, const std::string& why) { if (!condition) throw std::runtime_error(why); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
std::string Read(const fs::path& path) {
    std::ifstream input(path); Require(bool(input), "cannot inspect generation fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void AllocatorClosure(const fs::path& path) {
    fs::create_directories(path);
    BucketIdAllocator allocator(path.string(), 31, {{0, 7}, {8, 31}});
    std::error_code error; Require(allocator.Load(error) && !error, "allocator load failed");
    const auto add = [&](uint64_t generation, uint32_t slot, uint32_t span) {
        auto id = allocator.AllocateForL0(generation, generation, generation, slot, span, 4, 2, error);
        Require(!error && !id.empty(), "cannot allocate generation fixture");
        return allocator.ParseBucketId(id);
    };
    const auto a = add(0, 1, 1), b = add(0, 3, 1);
    const auto a_path = path / ("bucket-" + std::to_string(a) + ".l0gen");
    const auto b_path = path / ("bucket-" + std::to_string(b) + ".l0gen");
    const auto a_before = Read(a_path), b_before = Read(b_path);
    Require(!allocator.CloseSealedL0Cohort(0, 4, 2, error) && !error,
            "incomplete run was made compaction eligible");
    allocator.NotifyL0Complete(a);
    Require(!allocator.CloseSealedL0Cohort(0, 4, 2, error) && !error, "one incomplete source did not defer closure");
    allocator.NotifyL0Complete(b);
    Require(allocator.CloseSealedL0Cohort(0, 4, 2, error) && !error, "valid sealed cohort did not close");
    const auto runs = allocator.GetCompleteRunsInTier(0);
    Require(runs.size() == 2 && runs[0].generation_slot == 0 && runs[0].generation_span == 3 &&
            runs[1].generation_slot == 3 && runs[1].generation_span == 1, "closure did not cover logical holes");
    Require(Read(a_path) == a_before && Read(b_path) == b_before, "runtime closure rewrote recovery identity");
    Require(allocator.CloseSealedL0Cohort(0, 4, 2, error) && !error, "closure was not idempotent");
    const auto c = add(1, 0, 3), d = add(1, 2, 1);
    allocator.NotifyL0Complete(c); allocator.NotifyL0Complete(d);
    Require(!allocator.CloseSealedL0Cohort(1, 4, 2, error) && error == std::errc::state_not_recoverable,
            "overlapping spans were accepted as closure proof");
    const auto invalid = allocator.GetCompleteRunsInTier(0);
    Require(invalid[2].generation_span == 3 && invalid[3].generation_slot == 2,
            "invalid closure partially mutated ownership");
    Require(allocator.L0GenerationAtOrAfter(0) == 0 && allocator.L0GenerationAtOrAfter(1) == 1 &&
            !allocator.L0GenerationAtOrAfter(2), "live generation walk included history or skipped a cohort");
    Require(allocator.RemoveRun(a, error) && allocator.RemoveRun(b, error) && !error, "cannot retire old generation");
    const auto reused = add(2, 2, 1); allocator.NotifyL0Complete(reused);
    Require(allocator.CloseSealedL0Cohort(2, 4, 2, error) && !error, "physical generation reuse did not close");
    Require(allocator.CloseSealedL0Cohort(0, 4, 2, error) && !error, "retired generation touched its successor");
    const auto reused_runs = allocator.GetCompleteRunsInTier(0);
    Require(reused_runs.back().generation_seq == 2 && reused_runs.back().generation_slot == 0 &&
            reused_runs.back().generation_span == 4, "reused routing slot has incomplete coverage");
}
void CoFlushSingleton(const fs::path& root) {
    fs::create_directories(root);
    bool emitted = false;
    Ok(SstFileWriter::Write({}, (root / "source").string(), [&](auto* record, bool* end) {
        if (emitted) { *end = true; return Status{}; }
        emitted = true; record->key = "m"; record->value = "imported"; return Status{};
    }));
    // Existing native batch/coflush correctness geometry, with the public
    // prefixed family layout required by external ingestion.
    DatabaseConfig config; config.data_directory = (root / "db").string();
    config.disable_wal = false; config.size_tiered = true; config.rolling_bottom = true;
    config.column_family_key_space = true;
    config.num_memtables = 2; config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10; config.memtable_pipeline_budget_bytes = 8u << 20;
    config.memtable_expected_entry_bytes = 64; config.max_immutable_memtable_sets = 2;
    config.delayed_write_bytes_per_sec = 0; config.num_flush_threads = 1;
    config.num_flush_sort_threads = 2; config.num_compaction_threads = 1; config.merge_partitions = 2;
    config.k_l0 = config.k_general = 4; config.l0_max_generations = 4;
    config.trlmap_bit_space_power = 12; config.trlmap_lookahead_bits = 8;
    config.malloc_trim_interval_ms = 0; config.coalesced_l0_flush = true; config.fused_l0_promotion = false;
    const auto prefix = ColumnFamilyRegistry::Prefix(0);
    const std::string value(4096, 'v');
    size_t count = 0;
    const auto verify = [&](Database& db) {
        for (size_t i = 0; i < count; ++i) {
            const auto key = prefix + "k" + std::to_string(i); std::vector<uint8_t> found; std::error_code error;
            Require(db.Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), found, error) && !error &&
                    std::string(found.begin(), found.end()) == value, "coflush lost preceding point");
        }
        const auto key = prefix + "m"; std::vector<uint8_t> found; std::error_code error;
        Require(db.Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), found, error) && !error &&
                std::string(found.begin(), found.end()) == "imported", "coflush lost import");
    };
    {
        Database db(config);
        while (count < 4096 && !FlushOwnershipTestPeer::HasImmutable(db)) {
            const auto key = prefix + "k" + std::to_string(count);
            const auto error = db.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                                      reinterpret_cast<const uint8_t*>(value.data()), value.size());
            Require(!error, "cannot rotate native fixture"); ++count;
        }
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (FlushOwnershipTestPeer::Pending(db) == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        Require(FlushOwnershipTestPeer::Pending(db) == 1, "coflush singleton did not park");
        Ok(FlushOwnershipTestPeer::Ingest(db, (root / "source").string()));
        db.ForceFlush(); verify(db);
        Require(db.GetMemtablePipelineStats().peak_immutable_sets <= config.max_immutable_memtable_sets,
                "ingest exceeded immutable admission limit");
        db.Shutdown();
    }
    Database reopened(config); verify(reopened); reopened.Shutdown();
}
}
int main() {
    char pattern[] = "/tmp/axiom-ingest-cohort-closure-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const fs::path root(directory);
    try {
        AllocatorClosure(root / "allocator"); CoFlushSingleton(root / "coflush");
        fs::remove_all(root); std::cout << "PASS sealed L0 closure and coflush singleton progress\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
