// A long forward walk must submit independent reads into both existing slabs
// before waiting. Hold a real submission at its return boundary, then verify
// exact records, deferred failures, and destruction with every request drained.
#include "database.h"
#include "uring_read.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct ScanSessionTestPeer {
    static std::pair<std::string, off_t> Page(Database& db, size_t page) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        if (db.bucket_metadata_.size() != 1) throw std::runtime_error("fixture needs one disk run");
        const auto& md = *db.bucket_metadata_.begin()->second;
        if (page >= md.num_pages()) throw std::runtime_error("fixture page is outside its run");
        return {md.get_sstable_path(page, db.config_.data_directory),
                static_cast<off_t>(md.get_page_offset_in_sstable(page) * 4096)};
    }
};
struct UringReadTestPeer {
    static bool Available() { return UringRead::Tl().ok; }
    static bool Drained() {
        auto& r = UringRead::Tl();
        return !r.ok || (io_uring_sq_ready(&r.ring) == 0 && io_uring_cq_ready(&r.ring) == 0);
    }
};
}
namespace {
using namespace std::chrono_literals;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& s) { if (!s.ok()) throw std::runtime_error(s.ToString()); }
struct Hook {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, released = false, paired = false;
    unsigned accepted = 0;
    uint64_t minimum_offset = 5 * 4096;
};
thread_local Hook* active_hook = nullptr;
}
extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    auto* hook = active_hook;
    bool eligible = false, paired = false;
    unsigned paired_prefix = 0;
    if (hook && !hook->entered) {
        for (unsigned a = ring->sq.sqe_head; a != ring->sq.sqe_tail; ++a) {
            const auto& first = ring->sq.sqes[a & *ring->sq.kring_mask];
            if (first.opcode != IORING_OP_READ || first.len != 4 * 4096 ||
                first.off < hook->minimum_offset) continue;
            eligible = true;
            for (unsigned b = a + 1; b != ring->sq.sqe_tail; ++b) {
                const auto& next = ring->sq.sqes[b & *ring->sq.kring_mask];
                if (next.opcode == IORING_OP_READ && next.fd == first.fd &&
                    next.off == first.off + first.len &&
                    (next.addr + next.len <= first.addr || first.addr + first.len <= next.addr)) {
                    const unsigned prefix = b - ring->sq.sqe_head + 1;
                    if (!paired || prefix < paired_prefix) paired_prefix = prefix;
                    paired = true;
                }
            }
        }
    }
    const int result = __real_io_uring_submit(ring);
    if (eligible && result > 0) {
        std::unique_lock<std::mutex> lock(hook->mutex);
        hook->paired = paired && static_cast<unsigned>(result) >= paired_prefix;
        hook->accepted = static_cast<unsigned>(result);
        hook->entered = true;
        hook->changed.notify_all();
        hook->changed.wait(lock, [&] { return hook->released; });
    }
    return result;
}

namespace {
std::string Key(size_t i) {
    char key[24];
    std::snprintf(key, sizeof(key), "key/%08zu", i);
    return key;
}
std::string Value(size_t i, bool large) {
    std::string v = std::to_string(i) + ":";
    v.resize(large && i % 13 == 0 ? 20000 : 600, static_cast<char>('a' + i % 26));
    return v;
}
axiom::DatabaseConfig Config(const std::string& path, bool aligned) {
    // Separate correctness fixture; no representative profile is changed.
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.disable_wal = true;
    c.size_tiered = true;
    c.rolling_bottom = true;
    c.align_small_records = aligned;
    c.num_memtables = 2;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 4u << 20;
    c.memtable_pipeline_budget_bytes = 32u << 20;
    c.num_flush_threads = c.num_flush_sort_threads = 2;
    c.num_compaction_threads = c.merge_partitions = 2;
    c.k_l0 = c.k_general = 2;
    c.chunk_num_pages = 1;
    c.trlmap_bit_space_power = 12;
    c.malloc_trim_interval_ms = 0;
    return c;
}
void Walk(axiom::Database& db, size_t count, bool large) {
    auto it = db.NewIterator({});
    it->SeekToFirst();
    for (size_t i = 0; i < count; ++i) {
        Require(it->Valid(), "walk ended before its full model");
        Require(it->key().ToString() == Key(i) && it->value().ToString() == Value(i, large),
                "scan changed a key or value across the paired refill");
        it->Next();
    }
    Require(!it->Valid(), "walk returned an extra record");
    Ok(it->status());
    Require(axiom::UringReadTestPeer::Drained(), "scan retained a physical request");
}
void BoundedSubmission(axiom::Database& db, size_t count) {
    Hook hook;
    hook.minimum_offset = 4 * 4096;
    hook.released = true;
    active_hook = &hook;
    struct Reset { ~Reset() { active_hook = nullptr; } } reset;
    axiom::Database::ScanBuffer out;
    Ok(db.Scan({}, Key(0), count, &out));
    Require(out.entries.size() == count, "bounded scan ended before its full model");
    for (size_t i = 0; i < count; ++i) {
        const auto& entry = out.entries[i];
        Require(std::string(reinterpret_cast<const char*>(out.Key(i)), entry.key_len) == Key(i) &&
                std::string(reinterpret_cast<const char*>(out.Value(i)), entry.value_len) == Value(i, false),
                "bounded scan changed a key or value");
    }
    Require(hook.entered, "bounded fixture did not reach a physical refill");
    Require(!hook.paired && hook.accepted == 1,
            "bounded scan changed its established refill submission");
    Require(axiom::UringReadTestPeer::Drained(), "bounded scan retained a physical request");
}
void Submission(axiom::Database& db, size_t count) {
    Hook hook;
    auto worker = std::async(std::launch::async, [&] {
        Require(axiom::UringReadTestPeer::Available(), "fixture needs the available io_uring backend");
        active_hook = &hook;
        struct Reset { ~Reset() { active_hook = nullptr; } } reset;
        Walk(db, count, false);
    });
    bool entered, paired, held;
    {
        std::unique_lock<std::mutex> lock(hook.mutex);
        entered = hook.changed.wait_for(lock, 5s, [&] { return hook.entered; });
        paired = hook.paired && hook.accepted >= 2;
        held = worker.wait_for(0s) != std::future_status::ready;
        hook.released = true;
    }
    hook.changed.notify_all();
    worker.get(); // Drain even a rejected baseline before releasing the DB.
    Require(entered && held, "fixture did not hold a physical refill submission");
    Require(paired, "second independent slab read waited for the first refill");
}

void Corruption(axiom::Database& db) {
    // Initial seek reads page0, then pages1..4. The paired refill reads5..8
    // and9..12. Damage the latter: records from the former must remain visible.
    const auto [path, offset] = axiom::ScanSessionTestPeer::Page(db, 9);
    const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    Require(fd >= 0, "open corruption fixture");
    struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
    unsigned char original;
    Require(::pread(fd, &original, 1, offset + 50) == 1, "read corruption fixture");
    const unsigned char damaged = original ^ 1;
    Require(::pwrite(fd, &damaged, 1, offset + 50) == 1 && ::fsync(fd) == 0,
            "damage later prefetch page");
    auto it = db.NewIterator({});
    it->SeekToFirst();
    size_t returned = 0;
    while (it->Valid()) {
        Require(it->key().ToString() == Key(returned) &&
                it->value().ToString() == Value(returned, false), "corruption damaged an earlier valid record");
        ++returned;
        it->Next();
    }
    const bool corruption = it->status().IsCorruption();
    it.reset();
    Require(::pwrite(fd, &original, 1, offset + 50) == 1 && ::fsync(fd) == 0,
            "restore corruption fixture");
    Require(corruption, "later-page corruption was swallowed");
    // Six aligned records fit each fixture page. All nine preceding pages
    // must survive the speculative failure; a premature error returns30.
    Require(returned == 9 * 6, "speculative read error discarded a valid prefix");
    Require(axiom::UringReadTestPeer::Drained(), "corrupt scan retained a request");
}

void Exercise(const std::string& path, bool aligned, bool large) {
    constexpr size_t count = 1200;
    std::filesystem::create_directories(path);
    {
        axiom::Database db(Config(path, aligned));
        for (size_t i = 0; i < count; ++i) Ok(db.Put({}, Key(i), Value(i, large)));
        db.ForceFlush();
        if (aligned && !large) {
            BoundedSubmission(db, count);
            Submission(db, count);
            Corruption(db);
        }
        Walk(db, count, large);
        // Short seeks and direction changes must retain their existing model.
        auto it = db.NewIterator({});
        for (size_t i : {size_t{0}, size_t{17}, count / 2, count - 1}) {
            it->Seek(Key(i));
            Require(it->Valid() && it->key().ToString() == Key(i) &&
                    it->value().ToString() == Value(i, large), "repeated seek mismatch");
            if (i != 0) {
                it->Prev();
                Require(it->Valid() && it->key().ToString() == Key(i - 1) &&
                        it->value().ToString() == Value(i - 1, large), "direction change mismatch");
            }
        }
        it->SeekToFirst();
        for (size_t i = 0; i < 100; ++i) it->Next();
        Require(it->Valid(), "early-destruction fixture ended");
        Require(axiom::UringReadTestPeer::Drained(), "suspended iterator retained a request");
        db.Shutdown();
        Require(!it->Valid(), "iterator remained valid after shutdown");
        it.reset();
    }
    {
        axiom::Database db(Config(path, aligned));
        Walk(db, count, large);
        db.Shutdown();
    }
}
}

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-scan-buffer-fill-" + std::to_string(getpid()));
    try {
        std::filesystem::create_directories(root);
        for (bool aligned : {true, false}) for (bool large : {false, true})
            Exercise((root / (std::to_string(aligned) + std::to_string(large))).string(), aligned, large);
        std::filesystem::remove_all(root);
        std::cout << "PASS bounded and paired read submission, exact models, prefix corruption, destruction and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
