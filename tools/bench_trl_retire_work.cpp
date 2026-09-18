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

namespace axiom {
// Existing test friend is shared with the frozen C10 header. This diagnostic
// calls the real retirement kernel in both binaries, after identical untimed
// destination installation; no production hook or runtime switch is added.
struct TRLMapInPlaceInsertTestAccess {
    static TRLMap::PublishedChunkLockStats Retire(
        TRLMap& map, const std::vector<uint64_t>& hashes, std::vector<uint8_t>& masks,
        const std::vector<uint16_t>& sources) {
        auto freeze = map.AcquireSweepWidthFreeze();
        TRLMap::PublishedChunkLockStats stats;
        const auto removed = map.MutatePublishedRoutesBySortedProvenanceWidthFrozen(
            hashes.data(), masks.data(), hashes.size(), 1, sources, 8, nullptr,
            false, false, &stats);
        if (removed != hashes.size()) throw std::runtime_error("retirement count differs");
        return stats;
    }
};
}  // namespace axiom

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
    std::vector<std::vector<uint8_t>> masks;
    uint64_t read = 0, written = 0, allocated = 0;
    uint64_t inplace = 0, avoided = 0, streamed = 0, digest = UINT64_C(1469598103934665603);
    double cpu = 0, wall = 0;
    long faults = 0;
};

void Prepare(Map& map, Job& job, size_t worker, size_t chunks_per_worker,
             size_t residents, size_t rounds, size_t newcomers, unsigned chunk_bits) {
    std::array<std::vector<uint64_t>, 8> initial;
    for (uint64_t chunk = worker * chunks_per_worker;
         chunk < (worker + 1) * chunks_per_worker; ++chunk)
        for (size_t ordinal = 0; ordinal < residents; ++ordinal)
            initial[ordinal % 8].push_back(Hash(chunk, ordinal, chunk_bits));
    for (uint16_t value = 0; value < initial.size(); ++value)
        map.PutHashBatch(initial[value].data(), initial[value].size(), value);
    job.inputs.resize(rounds);
    job.masks.resize(rounds);
    std::vector<uint64_t> destination;
    for (size_t round = 0; round < rounds; ++round) {
        auto& input = job.inputs[round];
        auto& masks = job.masks[round];
        std::vector<std::pair<uint64_t, uint8_t>> coupled;
        input.reserve(chunks_per_worker * newcomers);
        masks.reserve(chunks_per_worker * newcomers);
        for (uint64_t chunk = worker * chunks_per_worker;
             chunk < (worker + 1) * chunks_per_worker; ++chunk)
            for (size_t n = 0; n < newcomers; ++n) {
                const size_t ordinal = round * newcomers + n;
                coupled.emplace_back(Hash(chunk, ordinal, chunk_bits),
                                     static_cast<uint8_t>(1u << (ordinal % 8)));
            }
        std::sort(coupled.begin(), coupled.end());
        for (auto [hash, mask] : coupled) {
            input.push_back(hash); masks.push_back(mask); destination.push_back(hash);
        }
    }
    map.PutHashBatch(destination.data(), destination.size(), 8);
}

void Verify(Map& map, Job& job, size_t worker, size_t chunks_per_worker,
            size_t residents, size_t rounds, size_t newcomers, unsigned chunk_bits) {
    const auto layouts = map.GetLevelLayout();
    for (uint64_t chunk = worker * chunks_per_worker;
         chunk < (worker + 1) * chunks_per_worker; ++chunk) {
        for (size_t li = 0; li < layouts.size(); ++li) {
            const auto index = layouts[li].baseChunk + chunk;
            std::vector<uint8_t> bytes(map.GetSerializedChunkSize(index));
            if (map.SerializeChunk(index, bytes.data(), bytes.size()) != bytes.size())
                throw std::runtime_error("checkpoint serialization failed");
            uint32_t count = 0;
            for (unsigned byte = 0; byte < 4; ++byte)
                count |= uint32_t{bytes.at(9 + byte)} << (8u * byte);
            if (count != (li == 0 ? residents - rounds * newcomers : rounds * newcomers))
                throw std::runtime_error("physical count differs");
            for (uint8_t byte : bytes)
                job.digest = (job.digest ^ byte) * UINT64_C(1099511628211);
        }
        for (size_t probe = 0; probe < 4; ++probe) {
            for (bool incoming : {false, true}) {
                const size_t moved = rounds * newcomers;
                const size_t ordinal = incoming
                    ? (probe * 31) % moved
                    : moved + (probe * 37) % (residents - moved);
                const auto candidates = map.GetByHash(Hash(chunk, ordinal, chunk_bits));
                if (std::find(candidates.begin(), candidates.end(), incoming ? 8 : ordinal % 8) == candidates.end())
                    throw std::runtime_error("acknowledged resident/newcomer route lost");
            }
        }
    }
}

void Run(size_t workers, size_t chunks_per_worker, size_t residents,
         size_t rounds, size_t newcomers, unsigned bits_per_entry) {
    const size_t chunks = workers * chunks_per_worker;
    if (chunks < 2 || (chunks & (chunks - 1)) != 0 ||
        workers == 0 || residents == 0 || rounds == 0 || newcomers == 0 ||
        rounds * newcomers >= residents)
        throw std::runtime_error("positive sizes and power-of-two total chunks required");
    const unsigned chunk_bits = static_cast<unsigned>(__builtin_ctzll(chunks));
    if (bits_per_entry < 4 || bits_per_entry > 64 ||
        chunk_bits + axiom::kTrlSlotsPerChunkLog2 + bits_per_entry - 4 > 64)
        throw std::runtime_error("unrepresentable packed geometry");
    Map::LevelConfig config;
    config.bitSpacePower = chunk_bits + axiom::kTrlSlotsPerChunkLog2;
    config.lookaheadBits = bits_per_entry - 4;
    config.valueBits = 3;
    config.valueMin = 0; config.valueMax = 7;
    auto destination = config;
    destination.valueBits = 0;
    destination.valueMin = destination.valueMax = 8;
    Map map(std::vector<Map::LevelConfig>{config, destination});
    map.SetInsertDeltaCap(0);
    for (uint16_t value = 0; value <= 8; ++value) map.NotifyBucketCreated(value);
    const std::vector<uint16_t> sources{0, 1, 2, 3, 4, 5, 6, 7};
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
                for (size_t round = 0; round < job.inputs.size(); ++round) {
                    const auto stats = axiom::TRLMapInPlaceInsertTestAccess::Retire(
                        map, job.inputs[round], job.masks[round], sources);
                    job.read += stats.resident_entries_read;
                    job.written += stats.result_entries_written;
                    job.allocated += stats.allocated_bytes;
                    job.inplace += stats.inplace_chunks;
                    job.avoided += stats.inplace_allocation_bytes_avoided;
                    job.streamed += stats.stream_chunks;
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
        sum.streamed += job.streamed;
        sum.faults += job.faults;
        sum.digest = Mix(sum.digest ^ job.digest);
    }
    const auto memory = map.GetMemoryBreakdown();
    if (memory.entries != chunks * residents)
        throw std::runtime_error("final route ledger differs");
    std::cout << std::setprecision(12)
        << "{\"workers\":" << workers << ",\"chunks\":" << chunks
        << ",\"bits_per_entry\":" << bits_per_entry
        << ",\"residents_per_chunk\":" << residents << ",\"rounds\":" << rounds
        << ",\"removals_per_chunk\":" << newcomers << ",\"wall_s\":" << wall
        << ",\"process_cpu_s\":" << Cpu(after) - Cpu(before)
        << ",\"worker_cpu_s\":" << sum.cpu
        << ",\"minor_faults\":" << after.ru_minflt - before.ru_minflt
        << ",\"resident_entries_read\":" << sum.read
        << ",\"result_entries_written\":" << sum.written
        << ",\"allocated_bytes\":" << sum.allocated
        << ",\"inplace_chunks\":" << sum.inplace
        << ",\"allocation_bytes_avoided\":" << sum.avoided
        << ",\"stream_chunks\":" << sum.streamed
        << ",\"final_entries\":" << memory.entries
        << ",\"final_capacity_bytes\":" << memory.buffer_cap_bytes
        << ",\"final_payload_bytes\":" << memory.buffer_used_bytes
        << ",\"checkpoint_digest\":\"" << sum.digest << "\"}\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 6 && argc != 7)
            throw std::runtime_error("workers chunks/worker residents/chunk rounds removals/chunk [bits/entry]");
        Run(std::stoull(argv[1]), std::stoull(argv[2]), std::stoull(argv[3]),
            std::stoull(argv[4]), std::stoull(argv[5]), argc == 7 ? std::stoul(argv[6]) : 12u);
    } catch (const std::exception& error) {
        std::cerr << "bounded TRL retirement diagnostic failed: " << error.what() << '\n';
        return 1;
    }
}
