#pragma once
#include <sqlite3.h>
#include <atomic>
#include <cstdint>

namespace relational_comparison {
struct SQLiteCheckpointStats {
    std::atomic<uint64_t> attempts{0}, completed{0}, busy{0}, errors{0}, maximum_frames{0};
    std::atomic<int> last_error{SQLITE_OK};
};

// SQLite invokes this callback after the transaction has committed and released
// its writer lock. RESTART uses SQLite's checkpoint/writer/read locks to finish
// backfill and let the next writer reuse the WAL. No application lock is added.
struct SQLiteRestartCheckpoint {
    int threshold = 0;
    SQLiteCheckpointStats* stats = nullptr;

    static int Hook(void* context, sqlite3* db, const char* schema, int frames) noexcept {
        auto& self = *static_cast<SQLiteRestartCheckpoint*>(context);
        if (frames < self.threshold) return SQLITE_OK;
        if (self.stats) {
            self.stats->attempts.fetch_add(1, std::memory_order_relaxed);
            auto peak = self.stats->maximum_frames.load(std::memory_order_relaxed);
            while (peak < uint64_t(frames) && !self.stats->maximum_frames.compare_exchange_weak(
                peak, uint64_t(frames), std::memory_order_relaxed)) {}
        }
        const int rc = sqlite3_wal_checkpoint_v2(db, schema, SQLITE_CHECKPOINT_RESTART, nullptr, nullptr);
        if (self.stats) {
            auto& count = rc == SQLITE_OK ? self.stats->completed :
                ((rc & 255) == SQLITE_BUSY ? self.stats->busy : self.stats->errors);
            count.fetch_add(1, std::memory_order_relaxed);
            if (rc != SQLITE_OK && (rc & 255) != SQLITE_BUSY)
                self.stats->last_error.store(rc, std::memory_order_relaxed);
        }
        // Another checkpointer or an old reader may prevent recycling within
        // the native busy timeout. The triggering transaction already committed:
        // reporting BUSY here would wrongly count it as an aborted transaction.
        // The next qualifying commit retries maintenance. Other errors are fatal
        // to this benchmark, never hidden or retried as transaction conflicts.
        // In particular, never expose SQLITE_LOCKED as a transaction conflict
        // after commit. Preserve the actual maintenance error in the counters.
        return rc == SQLITE_OK || (rc & 255) == SQLITE_BUSY ? SQLITE_OK : SQLITE_IOERR;
    }

    void Install(sqlite3* db, int pages, SQLiteCheckpointStats* counters) noexcept {
        threshold = pages;
        stats = counters;
        sqlite3_wal_hook(db, Hook, this);
    }
};
} // namespace relational_comparison
