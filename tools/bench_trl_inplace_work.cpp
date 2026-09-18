#include "trl_map.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <vector>
#include <sys/resource.h>

namespace {
using Map = axiom::TRLMap;
using Clock = std::chrono::steady_clock;

uint64_t Mix(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}
uint64_t Hash(uint64_t chunk, uint64_t ordinal, unsigned chunk_bits) {
    const unsigned suffix = 64 - chunk_bits;
    return (chunk << suffix) |
        (Mix((chunk << 32) ^ ordinal) & ((UINT64_C(1) << suffix) - 1));
}
double Seconds(timeval value) { return value.tv_sec + value.tv_usec / 1e6; }
double Cpu(const rusage& value) { return Seconds(value.ru_utime) + Seconds(value.ru_stime); }

struct Job {
    std::vector<std::vector<uint64_t>> inputs;
    uint64_t read = 0, written = 0, allocated = 0;
    uint64_t inplace = 0, avoided = 0, digest = UINT64_C(1469598103934665603);
    double cpu = 0, wall = 0;
    long faults = 0;
};

void Prepare(Map& map, Job& job, size_t worker, size_t chunks_per_worker,
             size_t residents, size_t rounds, size_t newcomers, unsigned chunk_bits) {
    std::vector<uint64_t> initial;
    initial.reserve(chunks_per_worker * residents);
    for (uint64_t chunk = worker * chunks_per_worker;
         chunk < (worker + 1) * chunks_per_worker; ++chunk)
        for (size_t ordinal = 0; ordinal < residents; ++ordinal)
            initial.push_back(Hash(chunk, ordinal, chunk_bits));
    map.PutHashBatch(initial.data(), initial.size(), 0);
    job.inputs.resize(rounds);
    for (size_t round = 0; round < rounds; ++round) {
        auto& input = job.inputs[round];
        input.reserve(chunks_per_worker * newcomers);
        for (uint64_t chunk = worker * chunks_per_worker;
             chunk < (worker + 1) * chunks_per_worker; ++chunk)
            for (size_t n = 0; n < newcomers; ++n)
                input.push_back(Hash(chunk, residents + round * newcomers + n, chunk_bits));
        std::sort(input.begin(), input.end());
    }
}

void Verify(Map& map, Job& job, size_t worker, size_t chunks_per_worker,
            size_t residents, size_t rounds, size_t newcomers, unsigned chunk_bits) {
    const auto layout = map.GetLevelLayout().at(0);
    for (uint64_t chunk = worker * chunks_per_worker;
         chunk < (worker + 1) * chunks_per_worker; ++chunk) {
        std::vector<uint8_t> bytes(map.GetSerializedChunkSize(layout.baseChunk + chunk));
        if (map.SerializeChunk(layout.baseChunk + chunk, bytes.data(), bytes.size()) != bytes.size())
            throw std::runtime_error("checkpoint serialization failed");
        uint32_t count = 0;
        for (unsigned byte = 0; byte < 4; ++byte)
            count |= uint32_t{bytes.at(9 + byte)} << (8u * byte);
        if (count != residents + rounds * newcomers)
            throw std::runtime_error("physical count differs");
        for (uint8_t byte : bytes)
            job.digest = (job.digest ^ byte) * UINT64_C(1099511628211);
        for (size_t probe = 0; probe < 4; ++probe) {
            for (bool incoming : {false, true}) {
                const size_t ordinal = incoming
                    ? residents + (probe * 31) % (rounds * newcomers)
                    : (probe * 37) % residents;
                const auto candidates = map.GetByHash(Hash(chunk, ordinal, chunk_bits));
                if (std::find(candidates.begin(), candidates.end(), incoming ? 3 : 0) == candidates.end())
                    throw std::runtime_error("acknowledged resident/newcomer route lost");
            }
        }
    }
}

void Run(size_t workers, size_t chunks_per_worker, size_t residents,
         size_t rounds, size_t newcomers) {
    const size_t chunks = workers * chunks_per_worker;
    if (chunks < 2 || (chunks & (chunks - 1)) != 0 ||
        workers == 0 || residents == 0 || rounds == 0 || newcomers == 0)
        throw std::runtime_error("positive sizes and power-of-two total chunks required");
    const unsigned chunk_bits = static_cast<unsigned>(__builtin_ctzll(chunks));
    Map::LevelConfig config;
    config.bitSpacePower = chunk_bits + axiom::kTrlSlotsPerChunkLog2;
    config.lookaheadBits = 8;
    config.valueBits = 3;
    config.valueMin = 0; config.valueMax = 7;
    Map map(std::vector<Map::LevelConfig>{config});
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreated(0); map.NotifyBucketCreated(3);
    std::vector<Job> jobs(workers);
    std::mutex mutex;
    std::condition_variable changed;
    size_t ready = 0, done = 0;
    bool go = false, verify = false;
    std::exception_ptr failure;
    std::vector<std::future<void>> tasks;
    struct OpenOnExit {
        std::mutex& mutex; std::condition_variable& changed; bool& go; bool& verify;
        ~OpenOnExit() {
            std::lock_guard<std::mutex> lock(mutex);
            go = verify = true; changed.notify_all();
        }
    } release{mutex, changed, go, verify};
    for (size_t worker = 0; worker < workers; ++worker) {
        tasks.push_back(std::async(std::launch::async, [&, worker] {
            auto& job = jobs[worker];
            bool ok = true;
            auto record_failure = [&] {
                std::lock_guard<std::mutex> lock(mutex);
                if (!failure) failure = std::current_exception();
                ok = false;
            };
            try { Prepare(map, job, worker, chunks_per_worker, residents,
                          rounds, newcomers, chunk_bits); }
            catch (...) { record_failure(); }
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++ready; changed.notify_all();
                changed.wait(lock, [&] { return go; });
            }
            rusage before{}, after{};
            ::getrusage(RUSAGE_THREAD, &before);
            const auto start = Clock::now();
            if (ok) try {
                for (const auto& input : job.inputs) {
                    auto freeze = map.AcquireSweepWidthFreeze();
                    Map::PublishedChunkLockStats stats;
                    map.PutPublishedHashBatchWidthFrozen(input.data(), nullptr,
                        input.size(), input.size(), 3, false, &stats, false);
                    job.read += stats.resident_entries_read;
                    job.written += stats.result_entries_written;
                    job.allocated += stats.allocated_bytes;
#ifndef AXIOM_INPLACE_REFERENCE
                    job.inplace += stats.inplace_chunks;
                    job.avoided += stats.inplace_allocation_bytes_avoided;
#endif
                }
            } catch (...) { record_failure(); }
            job.wall = std::chrono::duration<double>(Clock::now() - start).count();
            ::getrusage(RUSAGE_THREAD, &after);
            job.cpu = Cpu(after) - Cpu(before);
            job.faults = after.ru_minflt - before.ru_minflt;
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++done; changed.notify_all();
                // No early finisher verifies or frees data while peers are
                // still timed. This barrier is outside each worker's timer.
                changed.wait(lock, [&] { return verify; });
            }
            if (ok) Verify(map, job, worker, chunks_per_worker, residents,
                           rounds, newcomers, chunk_bits);
        }));
    }
    std::unique_lock<std::mutex> lock(mutex);
    changed.wait(lock, [&] { return ready == workers; });
    rusage before{}, after{};
    ::getrusage(RUSAGE_SELF, &before);
    const auto start = Clock::now();
    go = true; changed.notify_all();
    changed.wait(lock, [&] { return done == workers; });
    const double wall = std::chrono::duration<double>(Clock::now() - start).count();
    ::getrusage(RUSAGE_SELF, &after);
    verify = true; changed.notify_all(); lock.unlock();
    for (auto& task : tasks) task.get();
    if (failure) std::rethrow_exception(failure);
    Job sum;
    for (const auto& job : jobs) {
        sum.read += job.read; sum.written += job.written; sum.allocated += job.allocated;
        sum.inplace += job.inplace; sum.avoided += job.avoided; sum.cpu += job.cpu;
        sum.faults += job.faults;
        sum.digest = Mix(sum.digest ^ job.digest);
    }
    const auto memory = map.GetMemoryBreakdown();
    if (memory.entries != chunks * (residents + rounds * newcomers))
        throw std::runtime_error("final route ledger differs");
    std::cout << std::setprecision(12)
        << "{\"workers\":" << workers << ",\"chunks\":" << chunks
        << ",\"residents_per_chunk\":" << residents << ",\"rounds\":" << rounds
        << ",\"newcomers_per_chunk\":" << newcomers << ",\"wall_s\":" << wall
        << ",\"process_cpu_s\":" << Cpu(after) - Cpu(before)
        << ",\"worker_cpu_s\":" << sum.cpu
        << ",\"minor_faults\":" << after.ru_minflt - before.ru_minflt
        << ",\"resident_entries_read\":" << sum.read
        << ",\"result_entries_written\":" << sum.written
        << ",\"allocated_bytes\":" << sum.allocated
        << ",\"inplace_chunks\":" << sum.inplace
        << ",\"allocation_bytes_avoided\":" << sum.avoided
        << ",\"final_entries\":" << memory.entries
        << ",\"final_capacity_bytes\":" << memory.buffer_cap_bytes
        << ",\"final_payload_bytes\":" << memory.buffer_used_bytes
        << ",\"checkpoint_digest\":" << sum.digest << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 6) throw std::runtime_error("workers chunks/worker residents/chunk rounds newcomers/chunk");
        Run(std::stoull(argv[1]), std::stoull(argv[2]), std::stoull(argv[3]),
            std::stoull(argv[4]), std::stoull(argv[5]));
    } catch (const std::exception& error) {
        std::cerr << "bounded TRL work diagnostic failed: " << error.what() << '\n';
        return 1;
    }
}
