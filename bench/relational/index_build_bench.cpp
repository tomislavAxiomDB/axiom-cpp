// Online secondary-index build rate on one order_lines-shaped table.
// Diagnostic only: plain axiom::Options at the library defaults (the same
// memory budget, shard, flush and compaction counts as the recorded profile)
// on a filesystem directory, WAL on, durable commits. Not a comparison arm.
//
// usage: index_build_bench DIR ROWS LOADERS MAX_BUILD_SECONDS [UPDATERS]
// A negative MAX_BUILD_SECONDS runs only the updaters for that many seconds.
// Emits one JSON object per line. A positive MAX_BUILD_SECONDS stops the
// build there (the index stays BUILDING); zero builds to READY and verifies
// the index entry count against the table.
#include "axiom/relational.h"
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace r = axiom::relational;
using Json = nlohmann::json;
namespace {
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void Emit(const Json& row) { std::cout << row.dump() << std::endl; }
constexpr uint64_t kWarehouses = 64, kDistricts = 10, kLines = 10, kItems = 100000;

r::Schema Lines() {
    r::Schema schema; schema.name = "order_lines";
    for (const char* name : {"w", "d", "o", "l", "i", "quantity", "amount", "delivered", "carrier"})
        schema.columns.push_back({name, r::Type::kUint64});
    schema.columns.push_back({"padding", r::Type::kBytes});
    schema.primary_key = {0, 1, 2, 3};
    return schema;
}
r::Row Line(uint64_t n, uint64_t salt = 0) {
    const uint64_t l = n % kLines, order = n / kLines, d = order % kDistricts, w = (order / kDistricts) % kWarehouses,
        o = order / (kDistricts * kWarehouses);
    const uint64_t i = (n * 0x9E3779B97F4A7C15ull + salt) % kItems;
    return {w, d, o, l, i, uint64_t{5}, n % 10000, uint64_t{0}, uint64_t{0}, std::string(55, '\0')};
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 5 || argc > 6) throw std::runtime_error("usage: index_build_bench DIR ROWS LOADERS MAX_BUILD_SECONDS [UPDATERS]");
        const std::string dir = argv[1];
        const uint64_t rows = std::stoull(argv[2]), loaders = std::stoull(argv[3]);
        const double max_seconds = std::stod(argv[4]);
        const uint64_t updaters = argc == 6 ? std::stoull(argv[5]) : 0;
        if (std::filesystem::exists(dir)) throw std::runtime_error("directory must not exist");
        axiom::Options options;  // library defaults; WAL on
        std::unique_ptr<r::Database> db; Ok(r::Database::Open(options, dir, &db));
        r::TableId table; Ok(db->CreateTable(Lines(), &table));
        axiom::WriteOptions writes; writes.sync = true;
        // Load: contiguous primary-key ranges, transactions bounded by the
        // same 64 KiB WAL envelope the order loader records.
        const uint64_t per_tx = 65536 / 160;
        std::atomic<uint64_t> next{0}, loaded{0};
        const double load_begin = Now();
        {
            std::vector<std::thread> threads;
            for (uint64_t t = 0; t < loaders; ++t) threads.emplace_back([&] {
                for (;;) {
                    const uint64_t first = next.fetch_add(per_tx);
                    if (first >= rows) return;
                    std::unique_ptr<r::Transaction> tx; Ok(db->BeginTransaction(writes, {}, &tx));
                    const uint64_t end = std::min(rows, first + per_tx);
                    for (uint64_t n = first; n < end; ++n) Ok(tx->Insert(table, Line(n)));
                    Ok(tx->Commit()); loaded += end - first;
                }
            });
            std::thread progress([&] {
                while (loaded.load() < rows) {
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    Emit({{"event", "progress"}, {"phase", "load"}, {"rows", loaded.load()}, {"seconds", Now() - load_begin}});
                }
            });
            for (auto& thread : threads) thread.join();
            progress.join();
        }
        Ok(db->Flush());
        const double load_seconds = Now() - load_begin;
        Emit({{"event", "phase"}, {"phase", "load"}, {"rows", rows}, {"seconds", load_seconds}, {"rows_s", rows / load_seconds}});

        // Optional foreground updaters change the indexed column of random rows
        // while the build runs (each a durable single-row transaction).
        std::atomic<bool> stop{false}; std::atomic<uint64_t> updates{0}, update_conflicts{0};
        std::vector<std::thread> foreground;
        for (uint64_t t = 0; t < updaters; ++t) foreground.emplace_back([&, t] {
            std::mt19937_64 random(t + 1); uint64_t salt = 1;
            while (!stop.load(std::memory_order_relaxed)) {
                const uint64_t n = random() % rows; auto row = Line(n, ++salt);
                std::unique_ptr<r::Transaction> tx; Ok(db->BeginTransaction(writes, {}, &tx));
                const r::Row key{row[0], row[1], row[2], row[3]};
                auto status = tx->Update(table, key, row);
                if (status.ok()) status = tx->Commit();
                if (status.ok()) ++updates;
                else if (status.IsBusy() || status.code() == axiom::Status::Code::kAborted) { ++update_conflicts; (void)tx->Rollback(); }
                else Ok(status);
            }
        });
        if (max_seconds < 0) {
            // Updaters only, for -MAX_BUILD_SECONDS: the foreground commit path without a build.
            const double begin = Now(); const uint64_t before = updates.load();
            std::this_thread::sleep_for(std::chrono::duration<double>(-max_seconds));
            const double seconds = Now() - begin; const uint64_t done = updates.load() - before;
            stop = true; for (auto& thread : foreground) thread.join();
            Emit({{"event", "phase"}, {"phase", "updates"}, {"updaters", updaters}, {"seconds", seconds},
                  {"updates", done}, {"updates_s", done / seconds}, {"conflicts", update_conflicts.load()}});
            Emit({{"event", "complete"}, {"status", "PASS"}}); Ok(db->Close()); return 0;
        }

        r::Index index; index.name = "lines_by_item"; index.columns = {4};
        Ok(db->BeginIndex(table, index));
        const double build_begin = Now(); double last_emit = build_begin, last_batch = build_begin; uint64_t built = 0;
        r::Database::IndexBuildStats stats;
        const auto status = db->ResumeIndex(table, index.name, [&](uint64_t completed) {
            built = completed; const double now = Now(); last_batch = now;
            if (now - last_emit >= 5) {
                last_emit = now;
                Emit({{"event", "progress"}, {"phase", "build"}, {"rows", completed}, {"seconds", now - build_begin},
                      {"foreground_updates", updates.load()}, {"foreground_conflicts", update_conflicts.load()}});
            }
            if (max_seconds > 0 && now - build_begin >= max_seconds) throw std::runtime_error("time box reached");
        }, 0, &stats);
        const double build_seconds = Now() - build_begin;
        stop = true; for (auto& thread : foreground) thread.join();
        const bool timed_out = !status.ok() && status.ToString().find("time box reached") != std::string::npos;
        if (!status.ok() && !timed_out) Ok(status);
        Json result{{"event", "phase"}, {"phase", "build"}, {"progress_rows", built}, {"seconds", build_seconds},
                    {"rows_s", built / build_seconds}, {"complete", !timed_out}, {"foreground_updates", updates.load()},
                    {"foreground_conflicts", update_conflicts.load()},
                    {"batches", stats.batches}, {"batch_retries", stats.retries},
                    // From the last committed batch to ResumeIndex's return: READY publication.
                    {"last_batch_seconds", last_batch - build_begin}, {"publish_seconds", build_seconds - (last_batch - build_begin)},
                    {"ready_lock_seconds", stats.ready_lock_seconds}, {"ready_commit_seconds", stats.ready_commit_seconds}};
        if (!timed_out) {
            std::unique_ptr<r::Transaction> tx; Ok(db->BeginTransaction(writes, {}, &tx));
            std::unique_ptr<r::Cursor> cursor; r::ScanOptions scan; scan.projection = {4};
            Ok(tx->ScanIndex(table, index.name, scan, &cursor));
            uint64_t entries = 0; while (cursor->Valid()) { ++entries; cursor->Next(); }
            Ok(cursor->status()); Ok(tx->Rollback());
            if (entries != rows) throw std::runtime_error("index entry count " + std::to_string(entries) + " != rows " + std::to_string(rows));
            result["index_entries"] = entries;
        }
        Emit(result);
        Ok(db->Close());
        Emit({{"event", "complete"}, {"status", "PASS"}});
        return 0;
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}});
        return 1;
    }
}
