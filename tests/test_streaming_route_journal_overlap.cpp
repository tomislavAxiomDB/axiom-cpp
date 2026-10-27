#include "streaming_route_journal.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

// This test intercepts only the selected scratch file. Deliberately holding a
// pwrite proves useful append progress before completion; timing an ordinary
// run would not establish that dependency. Link with -Wl,--wrap=pwrite.
namespace {
using Journal = axiom::detail::StreamingRouteJournal;
constexpr auto kDeadline = std::chrono::seconds(3);
void Require(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

struct WriteScript {
    struct Attempt { off_t offset; size_t bytes; };
    dev_t device{};
    ino_t inode{};
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Attempt> attempts;
    std::vector<uint8_t> held_bytes;
    size_t hold_attempt = 1;
    bool partial_retry = false;
    int released_error = 0;
    bool entered = false, released = false, immutable = true;
    explicit WriteScript(const std::string& path) {
        struct stat st{};
        Require(::stat(path.c_str(), &st) == 0, "cannot identify journal file");
        device = st.st_dev; inode = st.st_ino;
    }
    bool Matches(int fd) const {
        struct stat st{};
        return ::fstat(fd, &st) == 0 && st.st_dev == device && st.st_ino == inode;
    }
    bool WaitEntered() {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, kDeadline, [&] { return entered; });
    }
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); released = true; }
        changed.notify_all();
    }
};
std::atomic<WriteScript*> active_script{nullptr};
struct ScriptScope {
    WriteScript& script;
    explicit ScriptScope(WriteScript& value) : script(value) {
        Require(active_script.exchange(&script) == nullptr, "nested write script");
    }
    ~ScriptScope() { script.Release(); active_script.store(nullptr); }
};

// Even a failed assertion releases blocked I/O before joining threads, so an
// old protocol produces an ordinary failed test instead of a test timeout.
struct Tasks {
    WriteScript& script;
    std::vector<std::future<void>> tasks;
    explicit Tasks(WriteScript& value) : script(value) {}
    template<class F> size_t Start(F&& operation) {
        tasks.push_back(std::async(std::launch::async, std::forward<F>(operation)));
        return tasks.size() - 1;
    }
    bool Done(size_t index) {
        return tasks[index].wait_for(kDeadline) == std::future_status::ready;
    }
    void Join() {
        script.Release();
        std::exception_ptr error;
        for (auto& task : tasks) {
            if (!task.valid()) continue;
            try { task.get(); } catch (...) { if (!error) error = std::current_exception(); }
        }
        if (error) std::rethrow_exception(error);
    }
    ~Tasks() {
        script.Release();
        for (auto& task : tasks) if (task.valid()) task.wait();
    }
};

size_t AppendAvailable(Journal& journal, const uint8_t* records, size_t count,
                       size_t producer, size_t minimum,
                       std::unique_lock<std::mutex>& lock, bool blocking) {
#ifdef AXIOM_TEST_ORIGINAL_JOURNAL_PROTOCOL
    // Negative control against the original header: build this exact test with
    // this definition. It must fail the overlap assertion, not compilation.
    (void)minimum; (void)blocking;
    journal.AppendProducerRecords(records, count, producer);
    return count;
#else
    const size_t done = journal.AppendProducerRecordsAvailable(
        records, count, producer, minimum, lock, blocking);
    Require(lock.owns_lock(), "append returned without restoring caller lock");
    return done;
#endif
}
void Abandon(Journal& journal) {
#ifndef AXIOM_TEST_ORIGINAL_JOURNAL_PROTOCOL
    journal.AbandonReadBuffer();
#else
    (void)journal;
#endif
}
std::vector<uint8_t> Records(uint64_t first, size_t count, size_t width, uint64_t page) {
    std::vector<uint8_t> records(count * (16u + width));
    for (size_t i = 0; i < count; ++i) {
        const uint64_t hash = first + i;
        uint8_t* at = records.data() + i * (16u + width);
        std::memcpy(at, &hash, 8);
        std::memcpy(at + 8, &page, 8);
        for (size_t b = 0; b < width; ++b)
            at[16u + b] = static_cast<uint8_t>(hash * 31u + b * 73u + (hash >> 8u));
    }
    return records;
}
void AppendAll(Journal& journal, const std::vector<uint8_t>& records, size_t width,
               size_t producer, size_t minimum, std::mutex& mutex) {
    std::unique_lock<std::mutex> lock(mutex);
    Require(AppendAvailable(journal, records.data(), records.size() / (16u + width),
                            producer, minimum, lock, true) == records.size() / (16u + width),
            "blocking append did not consume all records");
}
std::vector<uint64_t> ReadAll(Journal& journal, size_t count, size_t producers,
                             size_t width) {
    auto all = [](size_t) { return UINT64_MAX; };
    const auto extent = journal.BeginPublishedBatch(count, producers, all);
    Require(extent.has_value(), "complete journal extent not readable");
    std::vector<uint64_t> hashes;
    for (size_t block = 0; block < extent->block_count; ++block) {
        const auto view = journal.ReadPublishedBatchBlock(
            *extent, block, journal.BatchReadBuffer(), producers, all);
        for (size_t i = 0; i < view.count; ++i) {
            const uint8_t* at = view.records + i * (8u + width);
            uint64_t hash;
            std::memcpy(&hash, at, 8);
            hashes.push_back(hash);
            for (size_t b = 0; b < width; ++b)
                Require(at[8u + b] == static_cast<uint8_t>(
                            hash * 31u + b * 73u + (hash >> 8u)),
                        "overlap detached hash and exact provenance");
        }
    }
    Require(hashes.size() == count, "journal lost or duplicated records");
    journal.CommitPublishedBatch(*extent);
    return hashes;
}

void CheckOverlap(const std::string& directory, size_t width, bool retry, size_t producers = 3) {
    const std::string path = directory + "/overlap-" + std::to_string(width) +
        (retry ? "-retry" : "");
    axiom::CompactionRoutePipeline pipeline(1);
    {
        Journal journal(path, width, &pipeline, false, producers);
        std::mutex append_mutex;
        const size_t full = journal.block_records(), minimum = 2u * full;
        const auto head = Records(0, full, width, 100);
        const auto trigger = Records(full, 1, width, 3);
        const auto independent = Records(full + 1u, 13, width, 7);
        AppendAll(journal, head, width, 0, minimum, append_mutex);
        WriteScript script(path);
        script.partial_retry = retry;
        script.hold_attempt = retry ? 2u : 1u;
        ScriptScope scope(script);
        Tasks tasks(script);
        tasks.Start([&] { AppendAll(journal, trigger, width, 2, minimum, append_mutex); });
        Require(script.WaitEntered(), "eligible write never reached pwrite");
        const size_t follower = tasks.Start([&] {
            AppendAll(journal, independent, width, 1, minimum, append_mutex);
        });
        const bool overlapped = tasks.Done(follower);
        const bool hidden = journal.readable_records() == 0 && journal.written_bytes() == 0 &&
                            journal.physical_written_bytes() == 0;
        const auto unpublished = journal.BeginPublishedBatch(full, producers,
            [](size_t) { return UINT64_MAX; });
        tasks.Join();
        Require(overlapped, "independent same-domain append waited for the held pwrite");
        Require(hidden && !unpublished, "pending or partially written block became visible");
        Require(script.immutable, "another producer modified the in-flight direct-I/O buffer");
        Require(journal.readable_records() == full &&
                    journal.physical_written_bytes() == Journal::kBlockBytes &&
                    journal.pending_records() == full + 14u,
                "completion published alternate mutable bytes or miscounted prefix");
        journal.Finish();
        journal.Finish();
        const size_t total = full + 14u;
        const std::array<uint64_t, 3> requirements{100, 7, 3};
        for (size_t producer = 0; producer < 3; ++producer) {
            Require(!journal.BatchPublished(total, producers, [&](size_t p) {
                return p < requirements.size() ? requirements[p] - (p == producer ? 1u : 0u) : 0u;
            }), "buffer handoff lost cumulative producer requirement");
        }
        const auto hashes = ReadAll(journal, total, producers, width);
        for (size_t i = 0; i < full; ++i) Require(hashes[i] == i, "head order changed");
        for (size_t i = 0; i < 13; ++i)
            Require(hashes[full + i] == full + 1u + i, "independent append order changed");
        Require(hashes.back() == full && journal.pending_records() == 0 &&
                    journal.written_bytes() == 2u * Journal::kBlockBytes &&
                    pipeline.GetStats().scratch_write_bytes == Journal::kBlockBytes,
                "Finish changed tail ordering or charged a physical RAM-tail write");
        if (retry) {
            Require(script.attempts.size() == 4 && script.attempts[0].offset == 0 &&
                        script.attempts[0].bytes == Journal::kBlockBytes,
                    "partial/retry path did not exercise four exact attempts");
            for (size_t i = 1; i < 4; ++i)
                Require(script.attempts[i].offset == 4096 &&
                            script.attempts[i].bytes == Journal::kBlockBytes - 4096u,
                        "retry rewrote/skipped an already completed aligned prefix");
        }
    }
    Require(pipeline.GetStats().scratch_live_bytes == 0, "overlap scratch charge leaked");
}

void CheckFullAlternate(const std::string& directory) {
    const std::string path = directory + "/full-alternate";
    Journal journal(path, 2, nullptr, false, 3);
    Journal other(directory + "/independent-domain", 2, nullptr, false, 3);
    std::mutex append_mutex, other_mutex;
    const size_t full = journal.block_records(), minimum = 3u * full;
    const auto head = Records(0, full, 2, 100);
    const auto trigger = Records(2u * full + 1u, 1, 2, 3);
    const auto second = Records(full, full + 1u, 2, 7);
    const auto other_record = Records(99, 1, 2, 1);
    AppendAll(journal, head, 2, 0, minimum, append_mutex);
    WriteScript script(path);
    ScriptScope scope(script);
    std::mutex event_mutex;
    std::condition_variable event_changed;
    bool unrelated_done = false, blocking_entered = false;
    size_t consumed = 0;
    Tasks tasks(script);
    tasks.Start([&] { AppendAll(journal, trigger, 2, 2, minimum, append_mutex); });
    Require(script.WaitEntered(), "first write did not become pending");
    const size_t fill_alternate = tasks.Start([&] {
        std::unique_lock<std::mutex> lock(append_mutex);
        consumed = AppendAvailable(journal, second.data(), full + 1u, 1,
                                   minimum, lock, false);
    });
    Require(tasks.Done(fill_alternate) && consumed == full && journal.readable_records() == 0,
            "nonblocking append did not return exact full alternate prefix");
    tasks.Start([&] {
        axiom::detail::VisitStreamingDomainsReadyFirst(2, 0,
            [&](size_t domain, bool blocking) {
                if (domain == 1) {
                    AppendAll(other, other_record, 2, 1, minimum, other_mutex);
                    { std::lock_guard<std::mutex> lock(event_mutex); unrelated_done = true; }
                    event_changed.notify_all();
                    return true;
                }
                std::unique_lock<std::mutex> lock(append_mutex);
                if (blocking) {
                    { std::lock_guard<std::mutex> event_lock(event_mutex); blocking_entered = true; }
                    event_changed.notify_all();
                }
                consumed += AppendAvailable(journal, second.data() + consumed * 18u,
                    full + 1u - consumed, 1, minimum, lock, blocking);
                return consumed == full + 1u;
            });
    });
    bool reached;
    {
        std::unique_lock<std::mutex> lock(event_mutex);
        reached = event_changed.wait_for(lock, kDeadline,
            [&] { return unrelated_done && blocking_entered; });
    }
    const size_t observer = tasks.Start([&] {
        std::lock_guard<std::mutex> lock(append_mutex);
        Require(journal.pending_records() == 2u * full,
                "waiting append consumed bytes without available storage");
    });
    const bool released_mutex = tasks.Done(observer);
    tasks.Join();
    Require(reached && released_mutex, "full alternate buffer blocked other domains or held append mutex");
    Require(script.immutable && consumed == full + 1u, "alternate wait corrupted or lost a prefix");
    journal.Finish();
    other.Finish();
    auto hashes = ReadAll(journal, 2u * full + 2u, 3, 2);
    for (size_t i = 0; i < 2u * full; ++i) Require(hashes[i] == i, "full-buffer FIFO changed");
    std::sort(hashes.begin(), hashes.end());
    for (size_t i = 0; i < hashes.size(); ++i) Require(hashes[i] == i, "full-buffer conservation failed");
    Require(ReadAll(other, 1, 3, 2).front() == 99, "independent domain record lost");
}

enum class Consumer { Eligible, Queued, Active, Legacy };
void CheckConsumerOwnership(const std::string& directory, Consumer kind) {
    const std::string path = directory + "/consumer-" + std::to_string(static_cast<int>(kind));
    Journal journal(path, 9, nullptr, false, 3);
    std::mutex append_mutex;
    const size_t full = journal.block_records();
    const size_t minimum = kind == Consumer::Eligible ? full : 3u * full;
    const auto head = Records(0, full, 9, 100);
    const auto second = Records(full, full, 9, 7);
    const auto trigger = Records(2u * full, 1, 9, 3);
    AppendAll(journal, head, 9, 0, minimum, append_mutex);
    AppendAll(journal, second, 9, 1, minimum, append_mutex);
    auto all = [](size_t) { return UINT64_MAX; };
    std::optional<Journal::PublishedBatchReadExtent> extent;
    const uint8_t* borrowed = nullptr;
    size_t borrowed_count = 0;
    if (kind == Consumer::Queued)
        Require(journal.BatchPublished(full, 3, all), "queued consumer not admitted");
    if (kind == Consumer::Active) {
        extent = journal.BeginPublishedBatch(full, 3, all);
        Require(extent.has_value(), "active consumer not admitted");
    }
    if (kind == Consumer::Legacy)
        Require(journal.PeekPublished(3, all, &borrowed, &borrowed_count) && borrowed_count == full,
                "legacy consumer did not borrow full block");
    uint8_t* const original_read = journal.BatchReadBuffer();
    std::vector<uint8_t> saved;
    if (borrowed != nullptr) saved.assign(borrowed, borrowed + full * 17u);
    WriteScript script(path);
    ScriptScope scope(script);
    Tasks tasks(script);
    tasks.Start([&] { AppendAll(journal, trigger, 9, 2, minimum, append_mutex); });
    Require(script.WaitEntered(), "writer with eligible/owned reader never reached I/O");
    // While write completion is held, the existing reader must execute and
    // preserve every borrowed byte. Appender throughput cannot buy its storage.
    const size_t reader = tasks.Start([&] {
        Require(journal.BatchReadBuffer() == original_read, "writer took an eligible/owned reader buffer");
        if (kind == Consumer::Legacy) {
            Require(std::memcmp(borrowed, saved.data(), saved.size()) == 0,
                    "writer changed a live legacy Peek pointer");
            journal.Consume();
        } else {
            if (!extent) extent = journal.BeginPublishedBatch(full, 3, all);
            Require(extent.has_value(), "held write prevented published batch begin");
            const auto block = journal.ReadPublishedBatchBlock(
                *extent, 0, journal.BatchReadBuffer(), 3, all);
            Require(block.count == full, "reader lost admitted extent");
            for (size_t i = 0; i < full; ++i) {
                uint64_t hash;
                std::memcpy(&hash, block.records + i * 17u, 8);
                Require(hash == i, "owned read buffer returned a different block");
            }
            journal.CommitPublishedBatch(*extent);
        }
    });
    const bool read_during_write = tasks.Done(reader);
    tasks.Join();
    Require(read_during_write && script.immutable,
            "eligible consumer waited for unrelated write or changed its bytes");
    journal.Finish();
    const auto rest = ReadAll(journal, full + 1u, 3, 9);
    for (size_t i = 0; i < rest.size(); ++i) Require(rest[i] == full + i, "owned-reader suffix lost");
}

void CheckCacheGeneration(const std::string& directory) {
    const std::string path = directory + "/cache-generation";
    axiom::CompactionRoutePipeline pipeline(1);
    Journal journal(path, 2, &pipeline, false, 2);
    std::mutex append_mutex;
    const size_t full = journal.block_records(), minimum = 4u * full;
    const auto first = Records(0, full, 2, 100);
    const auto second = Records(full, full, 2, 7);
    const auto trigger = Records(2u * full, 1, 2, 8);
    AppendAll(journal, first, 2, 0, minimum, append_mutex);
    AppendAll(journal, second, 2, 1, minimum, append_mutex);
    auto blocked = [](size_t) { return uint64_t{0}; };
    const uint8_t* borrowed = nullptr;
    size_t borrowed_count = 0;
    Require(journal.PeekPublished(2, [](size_t) { return UINT64_MAX; },
                &borrowed, &borrowed_count) && borrowed_count == full,
            "stale-consume test did not first expose a whole block");
    Require(!journal.PeekPublished(2, blocked, &borrowed, &borrowed_count),
            "failed Peek accepted unpublished producer requirements");
    auto reject_stale_consume = [&](size_t pending) {
        bool rejected = false;
        try { journal.Consume(); }
        catch (const std::logic_error&) { rejected = true; }
        Require(rejected && journal.pending_records() == pending,
                "failed Peek released storage but retained stale Consume authority");
    };
    reject_stale_consume(2u * full);
    Require(!journal.BatchPublished(full, 2, blocked), "unpublished cached header admitted");
    const uint64_t first_probe = pipeline.GetStats().scratch_read_bytes;
    Require(!journal.BatchPublished(full, 2, blocked) &&
                pipeline.GetStats().scratch_read_bytes == first_probe,
            "same-generation failed probe did not retain cache");
    uint8_t* const old_read = journal.BatchReadBuffer();
    AppendAll(journal, trigger, 2, 1, minimum, append_mutex);
    Require(journal.BatchReadBuffer() != old_read, "released probe prevented eligible buffer handoff");
    reject_stale_consume(2u * full + 1u);
    Require(!journal.BatchPublished(full, 2, blocked) &&
                pipeline.GetStats().scratch_read_bytes == first_probe + 4096u,
            "new buffer generation reused stale cached header bytes");
    auto all = [](size_t) { return UINT64_MAX; };
    Require(journal.BatchPublished(full, 2, all), "cached header failed frontier advance");
    Abandon(journal); // admission rejected later; the queued lease must be releasable.
    auto extent = journal.BeginPublishedBatch(full, 2, all);
    Require(extent.has_value(), "abandoned admission could not retry");
    // A failed helper may overwrite its scratch; abandonment must revoke its
    // extent and permit the exact same cursor to be retried with a fresh token.
    std::memset(journal.BatchReadBuffer(), 0x5c, Journal::kBlockBytes);
    const auto stale = *extent;
    Abandon(journal);
    extent = journal.BeginPublishedBatch(full, 2, all);
    Require(extent.has_value(), "abandoned read could not retry");
    bool rejected = false;
    try { journal.CommitPublishedBatch(stale); }
    catch (const std::logic_error&) { rejected = true; }
    Require(rejected, "abandoned generation committed a stale extent");
    Abandon(journal);
    journal.Finish();
    const auto hashes = ReadAll(journal, 2u * full + 1u, 2, 2);
    for (size_t i = 0; i < hashes.size(); ++i) Require(hashes[i] == i, "cache retry changed records");
}

void CheckCancelledWrite(const std::string& directory, bool explicit_stop) {
    const std::string path = directory + (explicit_stop ? "/stopped-write" : "/failed-close");
    axiom::IoRetryContext context;
    axiom::IoRetryScope retry_scope(&context);
    Journal journal(path, 1, nullptr, false, 2);
    std::mutex append_mutex;
    const size_t full = journal.block_records(), minimum = 3u * full;
    const auto head = Records(0, full, 1, 100);
    const auto trigger = Records(2u * full, 1, 1, 1);
    const auto alternate = Records(full, full + 1u, 1, 7);
    AppendAll(journal, head, 1, 0, minimum, append_mutex);
    WriteScript script(path);
    script.released_error = explicit_stop ? EINTR : EIO;
    script.partial_retry = !explicit_stop;
    script.hold_attempt = explicit_stop ? 1u : 2u;
    ScriptScope scope(script);
    bool owner_failed = false, waiter_failed = false;
    std::mutex event_mutex;
    std::condition_variable event_changed;
    bool waiter_entering = false;
    Tasks tasks(script);
    auto expect_error = [&](bool& failed, auto&& operation) {
        try { operation(); }
        catch (const axiom::CompactionStopped&) { failed = explicit_stop; }
        catch (const axiom::IoShutdownError& error) { failed = !explicit_stop && error.code().value() == EIO; }
    };
    tasks.Start([&] {
        expect_error(owner_failed, [&] { AppendAll(journal, trigger, 1, 0, minimum, append_mutex); });
    });
    Require(script.WaitEntered(), "cancelled write never reached pwrite");
    const size_t fill_alternate = tasks.Start([&] {
        std::unique_lock<std::mutex> lock(append_mutex);
        Require(AppendAvailable(journal, alternate.data(), full + 1u, 1,
                    minimum, lock, false) == full, "cancel test did not fill alternate buffer");
    });
    Require(tasks.Done(fill_alternate), "cancel test could not fill alternate during write");
    tasks.Start([&] {
        expect_error(waiter_failed, [&] {
            std::unique_lock<std::mutex> lock(append_mutex);
            { std::lock_guard<std::mutex> event_lock(event_mutex); waiter_entering = true; }
            event_changed.notify_all();
            (void)AppendAvailable(journal, alternate.data() + full * 17u, 1, 1,
                                   minimum, lock, true);
        });
    });
    {
        std::unique_lock<std::mutex> lock(event_mutex);
        Require(event_changed.wait_for(lock, kDeadline, [&] { return waiter_entering; }),
                "cancel test waiter did not enter append");
    }
    const size_t observer = tasks.Start([&] {
        std::lock_guard<std::mutex> lock(append_mutex);
        Require(journal.pending_records() == 2u * full,
                "cancel test waiter advanced before write completion");
    });
    Require(tasks.Done(observer), "cancel test waiter did not release append mutex");
    context.BeginClose();
    if (explicit_stop) context.RequestCompactionStop();
    tasks.Join();
    Require(owner_failed && waiter_failed && journal.readable_records() == 0 &&
                journal.written_bytes() == 0 && journal.physical_written_bytes() == 0 &&
                script.immutable, "failed writer leaked prefix, lost cause, or stranded waiter");
    bool finish_failed = false;
    expect_error(finish_failed, [&] { journal.Finish(); });
    Require(finish_failed && journal.readable_records() == 0,
            "Finish published alternate bytes after predecessor failure");
    bool seal_failed = false;
    expect_error(seal_failed, [&] { journal.Seal(); });
    Require(seal_failed, "Seal ignored sticky predecessor failure");
}
}  // namespace

extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t bytes, off_t offset) {
    WriteScript* script = active_script.load();
    if (script == nullptr || !script->Matches(fd)) return __real_pwrite(fd, data, bytes, offset);
    size_t attempt;
    {
        std::unique_lock<std::mutex> lock(script->mutex);
        script->attempts.push_back({offset, bytes});
        attempt = script->attempts.size();
        if (attempt == script->hold_attempt) {
            const auto* first = static_cast<const uint8_t*>(data);
            script->held_bytes.assign(first, first + bytes);
            script->entered = true;
            script->changed.notify_all();
            script->changed.wait(lock, [&] { return script->released; });
            script->immutable = std::memcmp(data, script->held_bytes.data(), bytes) == 0;
            if (script->released_error != 0) { errno = script->released_error; return -1; }
        }
    }
    if (script->partial_retry) {
        if (attempt == 1) return __real_pwrite(fd, data, 4096, offset);
        if (attempt == 2 || attempt == 3) { errno = attempt == 2 ? EIO : EINTR; return -1; }
    }
    return __real_pwrite(fd, data, bytes, offset);
}

int main() {
    static_assert(Journal::kResidentBytes == 2u * Journal::kBlockBytes,
                  "overlap must retain exactly the two existing journal blocks");
    static_assert(sizeof(Journal) <= 4096u,
                  "journal control state must fit its existing per-domain allowance");
    char directory[] = "/tmp/axiom-stream-overlap-XXXXXX";
    if (::mkdtemp(directory) == nullptr) return 1;
    struct Cleanup { const char* path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{directory};
    try {
        // Keep this first: the original-protocol negative control fails this
        // real execution-boundary invariant after releasing/joining both tasks.
        CheckOverlap(directory, 1, false);
        CheckOverlap(directory, 2, true);
        CheckOverlap(directory, 9, false, 128);
        CheckFullAlternate(directory);
        for (Consumer kind : {Consumer::Eligible, Consumer::Queued, Consumer::Active, Consumer::Legacy})
            CheckConsumerOwnership(directory, kind);
        CheckCacheGeneration(directory);
        CheckCancelledWrite(directory, false);
        CheckCancelledWrite(directory, true);
        std::cout << "streaming journal overlap tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
