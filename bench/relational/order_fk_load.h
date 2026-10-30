#pragma once
#include "order_model.h"
#include "../workloads/read_workload_common.h"
#include "../workloads/load_work_queue.h"

namespace relational_comparison {
// The FK workload and its enforcement ablation use this same scheduler.
// Claims are whole ranges;
// parent readiness changes only after the callback has committed its range.
// A claimed-but-uncommitted parent never unlocks its children. Ready tables
// share the existing workers, with round-robin claims and no table-wide wave
// barrier: e.g. customers can load while unrelated stock chunks are in flight.
class ForeignKeyLoadQueue {
public:
    struct Chunk { Table table; uint64_t first, end; };
    ForeignKeyLoadQueue(const Shape& shape, size_t callers, const std::array<uint64_t, 10>& limits)
        : schemas_(Schemas(true)) {
        const auto counts = InitialCounts(shape);
        for (size_t t = 1; t < counts.size(); ++t) {
            remaining_[t].store(counts[t], std::memory_order_relaxed);
            queues_[t] = std::make_unique<LoadWorkQueue>(counts[t], callers, limits[t]);
        }
    }
    bool Claim(size_t& next, Chunk* chunk) {
        for (size_t n = 0; n < 9; ++n) {
            const size_t t = 1 + (next - 1 + n) % 9;
            if (!remaining_[t].load(std::memory_order_acquire)) continue;
            bool ready = true;
            for (const auto& fk : schemas_[t].foreign_keys)
                if (remaining_[fk.referenced_table].load(std::memory_order_acquire)) { ready = false; break; }
            if (ready && queues_[t]->Claim(chunk->first, chunk->end)) {
                chunk->table = Table(t); next = 1 + t % 9; return true;
            }
        }
        return false;
    }
    void Committed(const Chunk& chunk) {
        remaining_[chunk.table].fetch_sub(chunk.end - chunk.first, std::memory_order_release);
    }
    bool Done() const {
        for (size_t t = 1; t < remaining_.size(); ++t)
            if (remaining_[t].load(std::memory_order_acquire)) return false;
        return true;
    }
    Json Chunks() const {
        Json result = Json::object();
        for (size_t t = 1; t < queues_.size(); ++t) result[names[t]] = queues_[t]->chunk();
        return result;
    }
private:
    const std::array<r::Schema, 10> schemas_;
    std::array<std::unique_ptr<LoadWorkQueue>, 10> queues_;
    std::array<std::atomic<uint64_t>, 10> remaining_{};
};

// Factory owns a worker's connection. Its operation must commit the complete
// claimed range before returning; it must never disable FK or unique checks.
template<class Factory>
void ForeignKeyLoad(const Shape& shape, size_t callers, const std::array<uint64_t, 10>& limits, Factory factory) {
    Require(callers != 0, "FK load requires callers");
    ForeignKeyLoadQueue queue(shape, callers, limits);
    Emit({{"event","load-scheduling"},{"policy","fk-ready-chunks-v1"},{"chunk_rows",queue.Chunks()},
          {"transaction_scope","one committed bounded chunk; parent publication precedes child claims"}});
    struct Result { uint64_t rows = 0, entries = 0, finished = 0, idle_yields = 0; };
    struct alignas(64) Progress { std::atomic<uint64_t> rows{0}, entries{0}; };
    auto progress = std::make_unique<Progress[]>(callers);
    std::atomic<bool> start{false}, cancel{false}; std::atomic<size_t> ready{0};
    std::vector<std::future<Result>> jobs;
    struct Release { std::atomic<bool>& start; ~Release() { start.store(true, std::memory_order_release); } } release{start};
    for (size_t c = 0; c < callers; ++c) jobs.push_back(std::async(std::launch::async, [&, c] {
        bool announced = false;
        try {
            auto operation = factory(c); ready.fetch_add(1); announced = true;
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            Result result; size_t next = 1 + c % 9;
            while (!cancel.load(std::memory_order_relaxed) && !queue.Done()) {
                ForeignKeyLoadQueue::Chunk chunk;
                if (!queue.Claim(next, &chunk)) { ++result.idle_yields; std::this_thread::yield(); continue; }
                operation(chunk.table, chunk.first, chunk.end);
                queue.Committed(chunk);
                result.rows += chunk.end - chunk.first;
                result.entries += (chunk.end - chunk.first) * EntriesPerRow(chunk.table, true);
                progress[c].rows.store(result.rows, std::memory_order_relaxed);
                progress[c].entries.store(result.entries, std::memory_order_relaxed);
            }
            result.finished = Ns(); return result;
        } catch (...) { cancel.store(true); if (!announced) ready.fetch_add(1); throw; }
    }));
    while (ready.load() != callers) std::this_thread::yield();
    const auto begin = Ns(); start.store(true, std::memory_order_release);
    Result total; Json caller_rows = Json::array(), caller_seconds = Json::array(); std::exception_ptr error;
    for (auto& job : jobs) {
        while (job.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            uint64_t rows = 0, entries = 0;
            for (size_t c = 0; c < callers; ++c) { rows += progress[c].rows.load(); entries += progress[c].entries.load(); }
            Emit({{"event","progress"},{"phase","load"},{"completed",entries},{"rows",rows},
                  {"seconds",(Ns()-begin)/1e9},{"progress_unit","committed rows and automatic index entries"}});
        }
        try {
            const auto result = job.get(); total.rows += result.rows; total.entries += result.entries;
            total.finished = std::max(total.finished, result.finished); total.idle_yields += result.idle_yields;
            caller_rows.push_back(result.rows); caller_seconds.push_back((result.finished-begin)/1e9);
        } catch (...) { if (!error) error = std::current_exception(); }
    }
    if (error) std::rethrow_exception(error);
    Require(queue.Done() && total.entries == InitialEntries(shape, true), "FK initial entry count mismatch");
    const auto seconds = (total.finished-begin)/1e9;
    Emit({{"event","phase"},{"phase","load"},{"seconds",seconds},{"records",total.entries},
          {"rows",total.rows},{"index_entries",total.entries-total.rows},{"entries_s",total.entries/seconds},
          {"rows_s",total.rows/seconds},{"callers",callers},{"load_scheduling","fk-ready-chunks-v1"},
          {"caller_rows",caller_rows},{"caller_seconds",caller_seconds},{"idle_yields",total.idle_yields}});
}
} // namespace relational_comparison
