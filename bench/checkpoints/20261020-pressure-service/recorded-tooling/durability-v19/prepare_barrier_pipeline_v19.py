#!/usr/bin/env python3
"""Prepare a bounded WAL barrier pipeline patch; do not edit the live worktree."""
import difflib
import hashlib
import json
from pathlib import Path

root = Path('/home/ubuntu/axiom-pressure-service')
out = Path(__file__).resolve().parent / 'barrier-pipeline-v19'
out.mkdir(exist_ok=True)
changes = {}

def replace(text, old, new):
    assert text.count(old) == 1, (text.count(old), old[:100])
    return text.replace(old, new)

path = 'src/database.cpp'
old = text = (root / path).read_text()
text = replace(text, '''    bool expected = false;
    if (!wal_sync_busy_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel,
            std::memory_order_relaxed)) {
        wal_sync_busy_skips_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
''', '''    // The drainer is the sole producer. An executing barrier does not own
    // this pending slot: the next group's data writes can complete while the
    // worker persists the preceding group's catalog. At most one active and
    // one prepared barrier exist; the existing WAL buffers remain the bound.
    {
        std::lock_guard<std::mutex> lock(wal_sync_mutex_);
        if (wal_sync_pending_) {
            wal_sync_busy_skips_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
''')
text = replace(text, '''        wal_sync_busy_.store(false, std::memory_order_release);
        std::fprintf(stderr, "[wal-sync] schedule failed: %s\\n",''', '''        std::fprintf(stderr, "[wal-sync] schedule failed: %s\\n",''')
text = replace(text, '''        // Single-flight admission above makes an occupied slot impossible.
        if (wal_sync_pending_ || wal_sync_fd_ >= 0) std::abort();''', '''        // Only this drainer fills the slot. The worker takes an immutable
        // local copy before clearing it, including the durable ring prefix.
        if (wal_sync_pending_ || wal_sync_fd_ >= 0) std::abort();''')
text = replace(text, '''        wal_sync_pending_ = true;
    }
    wal_sync_requests_.fetch_add(1, std::memory_order_relaxed);''', '''        wal_sync_pending_ = true;
        wal_sync_busy_.store(true, std::memory_order_release);
        wal_sync_requests_.fetch_add(1, std::memory_order_relaxed);
    }''')
text = replace(text, '''    for (;;) {
        int sync_fd = -1;
        {
            std::unique_lock<std::mutex> lock(wal_sync_mutex_);''', '''    for (;;) {
        int sync_fd = -1;
        uint64_t mark = 0, before = 0;
        WalWritePipeline* pipeline = nullptr;
        std::string retired_path;
        {
            std::unique_lock<std::mutex> lock(wal_sync_mutex_);''')
text = replace(text, '''            sync_fd = wal_sync_fd_;
            wal_sync_fd_ = -1;
            wal_sync_pending_ = false;
        }

        int rc;''', '''            sync_fd = wal_sync_fd_;
            mark = wal_sync_mark_;
            before = wal_sync_before_;
            pipeline = wal_sync_pipeline_;
            retired_path = std::move(wal_sync_retired_path_);
            wal_sync_fd_ = -1;
            wal_sync_pending_ = false;
        }
        // Slot release permits the next data submission immediately. No WAL
        // or publication mutex is held during the current durability barrier.
        { std::lock_guard<std::mutex> wake(wal_drain_mutex_); wal_drain_cv_.notify_one(); }

        int rc;''')
text = replace(text, '''            if (wal_sync_pipeline_ != nullptr && wal_sync_mark_ != 0) {
                if (const auto error = wal_sync_pipeline_->WaitCompleted(wal_sync_mark_)) {''', '''            if (pipeline != nullptr && mark != 0) {
                if (const auto error = pipeline->WaitCompleted(mark)) {''')
text = replace(text, '''            if (!wal_sync_retired_path_.empty()) WaitWalRetired(wal_sync_retired_path_);''', '''            if (!retired_path.empty()) WaitWalRetired(retired_path);''')
text = replace(text, '''                wal_durable_before_.store(wal_sync_before_, std::memory_order_release);
            wal_sync_busy_.store(false, std::memory_order_release);''', '''                wal_durable_before_.store(before, std::memory_order_release);
            wal_sync_busy_.store(wal_sync_pending_, std::memory_order_release);''')
text = replace(text, '''                return wal_drain_stop_.load(std::memory_order_relaxed) ||
                    (wal_sync_wanted_.load(std::memory_order_acquire) >
                     wal_durable_before_.load(std::memory_order_acquire) &&
                     !wal_error_.load(std::memory_order_acquire) && dirty_since_fsync &&
                     !wal_sync_busy_.load(std::memory_order_acquire));''', '''                if (wal_drain_stop_.load(std::memory_order_relaxed) ||
                    c.seq.load(std::memory_order_acquire) == wal_ring_deq_.position + 1)
                    return true;
                if (wal_sync_wanted_.load(std::memory_order_acquire) <=
                    wal_durable_before_.load(std::memory_order_acquire) ||
                    wal_error_.load(std::memory_order_acquire) || !dirty_since_fsync)
                    return false;
                // A ready ring cell or a free pending slot is work, even while
                // an older barrier executes. Do not defer it to the idle poll.
                std::lock_guard<std::mutex> lock(wal_sync_mutex_);
                return !wal_sync_pending_;''')
changes[path] = (old, text)

path = 'src/database_wal.cpp'
old = text = (root / path).read_text()
text = replace(text, '''    if (wal_durable_before_.load(std::memory_order_acquire) >= mark) return {};
    auto wanted''', '''    if (wal_durable_before_.load(std::memory_order_acquire) >= mark) return {};
    // Waiting for this database's durable prefix is foreground engine work.
    // Public transactions release publication/key ownership before this call;
    // counting the wait as time between requests misreports blocked clients as
    // idle capacity to the pressure scheduler. Enter supports nested callers.
    const auto caller = caller_slack_.Enter();
    auto wanted''')
changes[path] = (old, text)

path = 'tests/test_wal_durability.cpp'
old = text = (root / path).read_text()
text = replace(text, '''    static uint64_t LoggedLast(Database& db) {''', '''    static uint64_t ActiveCallers(Database& db) {
        return db.caller_slack_.Sum().active;
    }
    static uint64_t LoggedLast(Database& db) {''')
start = text.index('void Group(')
end = text.index('\naxiom::Options Options()', start)
group = text[start:end]
group = replace(group, '''    std::promise<void> entered, release;
    auto released = release.get_future().share();
    std::atomic<bool> once{true};
    axiom::WalDurabilityTestPeer::BeforeSync(db, [&] {
        if (once.exchange(false)) { entered.set_value(); released.wait(); }
    });''', '''    std::promise<void> entered, release, next_entered, next_release;
    auto released = release.get_future().share();
    auto next_released = next_release.get_future().share();
    std::atomic<unsigned> barriers{0};
    axiom::WalDurabilityTestPeer::BeforeSync(db, [&] {
        const auto barrier = barriers.fetch_add(1);
        if (barrier == 0) { entered.set_value(); released.wait(); }
        if (barrier == 1) { next_entered.set_value(); next_released.wait(); }
    });''')
group = replace(group, '''    struct Release { std::promise<void>& promise; bool done = false;
        ~Release() { if (!done) promise.set_value(); }
    } release_guard{release};
    Check(entered.get_future().wait_for(5s) == std::future_status::ready, "no sync request");
    for (unsigned i = 1; i != 8; ++i) start(i);''', '''    struct Release {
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
    for (unsigned i = 2; i != 8; ++i) start(i);''')
group = replace(group, '''    release.set_value(); release_guard.done = true;
    for (auto& commit : commits) Ok(commit.get());''', '''    const auto accounting_deadline = std::chrono::steady_clock::now() + 5s;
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
    for (auto& commit : commits) Ok(commit.get());''')
group = replace(group, 'PASS independent append/publication and grouped durable acknowledgement',
                'PASS independent WAL data completion, ordered barriers and grouped acknowledgement')
text = text[:start] + group + text[end:]
changes[path] = (old, text)

patch = ''
manifest = {}
for path, (old, text) in changes.items():
    destination = out / path
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(text)
    patch += ''.join(difflib.unified_diff(old.splitlines(True), text.splitlines(True),
                                        fromfile='a/' + path, tofile='b/' + path))
    manifest[path] = {'before': hashlib.sha256(old.encode()).hexdigest(),
                      'after': hashlib.sha256(text.encode()).hexdigest()}
(out / 'pending.patch').write_text(patch)
(out / 'source-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
print(json.dumps({'state': 'PREPARED_NOT_APPLIED', 'files': list(changes),
                  'patch_bytes': len(patch)}))
