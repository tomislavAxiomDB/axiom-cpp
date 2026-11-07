#pragma once

#include "axiom/db.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace axiom_bench {

struct VerificationHooks {
    std::function<void(size_t)> before_range;
    std::function<void(size_t)> after_range;
};

struct VerificationResult {
    uint64_t records = 0;
    size_t workers = 0;
};

// Model provides Size(), KeyAt(ordinal), and ValueAt(ordinal, private_scratch).
// Keys must be strictly increasing. Model data is immutable and bounded;
// verification never builds a journal or a container proportional to row count.
// Each range checks every expected key/value and exhausts its iterator. Bounds
// partition the ENTIRE keyspace, including gaps and the unbounded outer ranges,
// so an unexpected key cannot hide between expected-key partitions.
template <class Model>
VerificationResult VerifyModel(axiom::DB& db, const Model& model, size_t requested_workers,
                               axiom::Snapshot snapshot = {},
                               const VerificationHooks* hooks = nullptr) {
    if (requested_workers == 0) throw std::invalid_argument("verification needs a positive worker count");
    const uint64_t count = model.Size();
    const size_t workers = static_cast<size_t>(std::min<uint64_t>(requested_workers, std::max<uint64_t>(1, count)));
    if (!snapshot) snapshot = db.GetSnapshot();
    if (!snapshot) throw std::runtime_error("missing verification snapshot");
    struct Range {
        uint64_t begin, end;
        std::string lower, upper;
        uint64_t verified = 0;
    };
    std::vector<Range> ranges;
    ranges.reserve(workers);
    uint64_t begin = 0;
    for (size_t i = 0; i < workers; ++i) {
        const uint64_t end = begin + count / workers + (i < count % workers ? 1 : 0);
        ranges.push_back({begin, end, i ? model.KeyAt(begin) : std::string{},
                          i + 1 < workers ? model.KeyAt(end) : std::string{}, 0});
        begin = end;
    }
    std::atomic<bool> cancelled{false};
    std::mutex failure_mutex;
    std::exception_ptr failure;
    const auto work = [&](size_t index) {
        try {
            if (hooks && hooks->before_range) hooks->before_range(index);
            if (cancelled.load(std::memory_order_relaxed)) return;
            auto& range = ranges[index];
            axiom::ReadOptions read;
            read.snapshot = snapshot;
            if (index) read.iterate_lower_bound = axiom::Slice(range.lower);
            if (index + 1 < workers) read.iterate_upper_bound = axiom::Slice(range.upper);
            // Iterator and its thread-local workspace belong to this worker.
            // Shared snapshot/model/bounds outlive every worker, including on
            // read failure, allocation failure or partial thread creation.
            auto iterator = db.NewIterator(read);
            if (!iterator) throw std::runtime_error("missing verification iterator");
            iterator->SeekToFirst();
            std::string scratch;
            for (uint64_t ordinal = range.begin; ordinal < range.end; ++ordinal) {
                if (cancelled.load(std::memory_order_relaxed)) return;
                const std::string key = model.KeyAt(ordinal);
                const axiom::Slice value = model.ValueAt(ordinal, scratch);
                if (!iterator->Valid() || iterator->key().compare(key) != 0 ||
                    iterator->value().compare(value) != 0) {
                    if (!iterator->status().ok()) throw std::runtime_error(iterator->status().ToString());
                    throw std::runtime_error("destination key/value model mismatch at " + key);
                }
                ++range.verified;
                iterator->Next();
            }
            if (iterator->Valid()) throw std::runtime_error("unexpected extra destination key: " + iterator->key().ToString());
            if (!iterator->status().ok()) throw std::runtime_error(iterator->status().ToString());
            if (hooks && hooks->after_range) hooks->after_range(index);
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(failure_mutex);
                if (!failure) failure = std::current_exception();
            }
            cancelled.store(true, std::memory_order_relaxed);
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(workers - 1);
    const auto join = [&] { for (auto& thread : threads) if (thread.joinable()) thread.join(); };
    try {
        for (size_t i = 1; i < workers; ++i) threads.emplace_back(work, i);
        work(0);
    } catch (...) {
        cancelled.store(true, std::memory_order_relaxed);
        join();
        throw;
    }
    join();
    if (failure) std::rethrow_exception(failure);
    uint64_t verified = 0;
    for (const auto& range : ranges) verified += range.verified;
    if (verified != count) throw std::runtime_error("verification ended before the complete model");
    return {verified, workers};
}

} // namespace axiom_bench
