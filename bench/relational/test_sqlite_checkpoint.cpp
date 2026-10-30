#include "sqlite_checkpoint.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace c = relational_comparison;
void Need(bool yes, const char* message) { if (!yes) throw std::runtime_error(message); }
struct Db {
    sqlite3* p = nullptr;
    c::SQLiteRestartCheckpoint checkpoint;
    Db(const std::string& file, int timeout, c::SQLiteCheckpointStats* stats = nullptr, int pages = 0) {
        Need(sqlite3_open_v2(file.c_str(), &p, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr) == SQLITE_OK, "open");
        sqlite3_busy_timeout(p, timeout);
        Exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON");
        if (stats) checkpoint.Install(p, pages, stats);
    }
    ~Db() { if (p) Need(sqlite3_close(p) == SQLITE_OK, "close"); }
    int Try(const std::string& sql) { return sqlite3_exec(p, sql.c_str(), nullptr, nullptr, nullptr); }
    void Exec(const std::string& sql) {
        if (Try(sql) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(p));
    }
    int64_t Int(const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        Need(sqlite3_prepare_v2(p, sql.c_str(), -1, &s, nullptr) == SQLITE_OK, "prepare");
        Need(sqlite3_step(s) == SQLITE_ROW, "scalar");
        const auto n = sqlite3_column_int64(s, 0);
        Need(sqlite3_step(s) == SQLITE_DONE, "scalar cardinality");
        sqlite3_finalize(s); return n;
    }
    void Integrity() {
        sqlite3_stmt* s = nullptr;
        Need(sqlite3_prepare_v2(p, "PRAGMA integrity_check", -1, &s, nullptr) == SQLITE_OK, "integrity prepare");
        Need(sqlite3_step(s) == SQLITE_ROW && std::string(reinterpret_cast<const char*>(sqlite3_column_text(s, 0))) == "ok", "integrity");
        Need(sqlite3_step(s) == SQLITE_DONE, "integrity cardinality"); sqlite3_finalize(s);
    }
    int Frames() {
        int log = -1, done = -1;
        Need(sqlite3_wal_checkpoint_v2(p, "main", SQLITE_CHECKPOINT_NOOP, &log, &done) == SQLITE_OK, "frame query");
        return log;
    }
};

int main(int argc, char** argv) {
    try {
        Need(argc == 4, "usage: test_sqlite_checkpoint NEW_DIRECTORY THRESHOLD_PAGES BUSY_TIMEOUT_MS");
        const std::filesystem::path root(argv[1]);
        Need(std::filesystem::create_directory(root), "new fixture directory required");
        const int threshold = std::stoi(argv[2]), timeout = std::stoi(argv[3]);
        Need(threshold > 0 && timeout > 0, "positive recorded settings");
        const auto held = (root / "held.db").string();
        {
            Db init(held, timeout);
            const auto bytes = init.Int("PRAGMA page_size") * threshold;
            init.Exec("CREATE TABLE t(id INTEGER PRIMARY KEY,v INTEGER NOT NULL,p BLOB NOT NULL); INSERT INTO t VALUES(1,0,zeroblob(" + std::to_string(bytes) + "))");
            init.Exec("PRAGMA wal_checkpoint(TRUNCATE)");
            Db reader(held, timeout);
            reader.Exec("BEGIN"); Need(reader.Int("SELECT v FROM t") == 0, "old snapshot");
            c::SQLiteCheckpointStats stats;
            // A short busy timeout is specific to this directed correctness
            // fixture. The concurrent stress below retains the recorded timeout.
            Db writer(held, 20, &stats, threshold);
            writer.Exec("BEGIN IMMEDIATE; UPDATE t SET v=v+1,p=randomblob(" + std::to_string(bytes) + "); COMMIT");
            Need(stats.busy > 0 && stats.errors == 0, "old reader must make restart busy");
            Need(sqlite3_get_autocommit(writer.p) && writer.Int("SELECT v FROM t") == 1, "busy checkpoint must preserve committed write");
            Need(reader.Int("SELECT v FROM t") == 0, "reader snapshot changed");
            reader.Exec("ROLLBACK");
            writer.Exec("UPDATE t SET v=v+1");
            Need(stats.completed > 0, "restart must complete after reader release");
            const int before = writer.Frames();
            writer.Exec("UPDATE t SET v=v+1");
            Need(writer.Frames() < before && writer.Frames() < threshold, "next writer must recycle WAL");
            Need(writer.Int("SELECT v FROM t") == 3, "committed totals");
            c::SQLiteCheckpointStats bad_stats;
            c::SQLiteRestartCheckpoint bad;
            bad.threshold = threshold; bad.stats = &bad_stats;
            Need(c::SQLiteRestartCheckpoint::Hook(&bad, writer.p, "absent-schema", threshold) == SQLITE_IOERR,
                 "maintenance error must be fatal, not a transaction conflict");
            Need(bad_stats.errors == 1 && bad_stats.last_error != SQLITE_OK, "native checkpoint error retained");
        }
        { Db reopened(held, timeout); Need(reopened.Int("SELECT v FROM t") == 3, "reopened committed totals"); reopened.Integrity(); }

        const auto stress = (root / "stress.db").string();
        constexpr int workers = 16, transactions = 40; // Bounded correctness stress, not a throughput score.
        c::SQLiteCheckpointStats stats;
        Db control(stress, timeout);
        const auto page = control.Int("PRAGMA page_size");
        const auto payload = page * threshold / 8;
        control.Exec("CREATE TABLE t(id INTEGER PRIMARY KEY,v INTEGER NOT NULL,p BLOB NOT NULL)");
        for (int i = 0; i < workers; ++i)
            control.Exec("INSERT INTO t VALUES(" + std::to_string(i) + ",0,zeroblob(" + std::to_string(payload) + "))");
        control.Exec("PRAGMA wal_checkpoint(TRUNCATE)");
        std::atomic<bool> done{false}, failed{false};
        std::atomic<uint64_t> peak{0}, admission_retries{0};
        std::thread monitor([&] {
            while (!done.load()) {
                std::error_code error;
                const auto size = std::filesystem::file_size(stress + "-wal", error);
                if (!error) peak.store(std::max(peak.load(), size));
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        std::vector<std::thread> threads;
        for (int id = 0; id < workers; ++id) threads.emplace_back([&, id] {
            try {
                Db db(stress, timeout, &stats, threshold);
                for (int n = 0; n < transactions; ++n) {
                    int rc;
                    while ((rc = db.Try("BEGIN IMMEDIATE")) == SQLITE_BUSY) ++admission_retries;
                    Need(rc == SQLITE_OK, "writer admission");
                    db.Exec("UPDATE t SET v=v+1,p=randomblob(" + std::to_string(payload) + ") WHERE id=" + std::to_string(id));
                    db.Exec("COMMIT");
                }
            } catch (const std::exception& e) { std::cerr << e.what() << '\n'; failed.store(true); }
        });
        for (auto& t : threads) t.join(); done.store(true); monitor.join();
        Need(!failed && stats.errors == 0 && stats.completed > 1, "concurrent checkpoint progress");
        Need(control.Int("SELECT sum(v) FROM t") == workers * transactions, "concurrent committed totals");
        Need(control.Int("SELECT min(v) FROM t") == transactions, "all writers progressed");
        Need(peak < uint64_t(payload) * workers * transactions / 4, "WAL failed to recycle repeatedly under concurrent writers");
        control.Integrity();
        std::cout << "{\"state\":\"PASS\",\"workers\":" << workers
                  << ",\"commits\":" << workers * transactions << ",\"payload_bytes_per_update\":" << payload
                  << ",\"peak_wal_bytes\":" << peak << ",\"checkpoint_attempts\":" << stats.attempts
                  << ",\"checkpoint_completed\":" << stats.completed << ",\"checkpoint_busy\":" << stats.busy
                  << ",\"maximum_frames\":" << stats.maximum_frames
                  << ",\"admission_retries\":" << admission_retries << "}\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
