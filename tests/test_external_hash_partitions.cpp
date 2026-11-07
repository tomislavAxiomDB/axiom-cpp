#include "external_hash_partitions.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <unistd.h>

namespace {
thread_local bool track_maps = false;
thread_local size_t live_maps = 0, peak_maps = 0;
}
extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" int __real_munmap(void*, size_t);
extern "C" void* __wrap_mmap(void* at, size_t bytes, int protection, int flags, int fd, off_t offset) {
    void* result = __real_mmap(at, bytes, protection, flags, fd, offset);
    if (track_maps && result != MAP_FAILED) {
        live_maps += bytes; peak_maps = std::max(peak_maps, live_maps);
    }
    return result;
}
extern "C" int __wrap_munmap(void* at, size_t bytes) {
    const int result = __real_munmap(at, bytes);
    if (track_maps && result == 0) live_maps -= bytes;
    return result;
}

namespace axiom {
struct TRLMapDistinctHashTestAccess {
    using Registers = std::array<uint8_t, TRLMap::kDistinctHllRegisters>;
    static Registers Snapshot(const TRLMap& map) {
        Registers result{};
        for (size_t i = 0; i != result.size(); ++i)
            result[i] = map.distinct_hll_[i].load(std::memory_order_relaxed);
        return result;
    }
    static uint64_t Count(const TRLMap& map) {
        return map.distinct_hll_observations_.load(std::memory_order_relaxed);
    }
};
}

namespace {
using axiom::detail::ExternalHashPartitions;
namespace fs = std::filesystem;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Empty(const fs::path& root) {
    const axiom::storage::fs::directory_iterator files(root);
    Require(files.begin() == files.end(), "partition scratch survived cleanup");
}
// Small algorithm-fixture allowance, independent of the production profile.
constexpr size_t kCapacity = 4096, kBlock = 4096;

auto Source(const std::vector<uint64_t>& hashes) {
    return [&](const auto& emit) {
        for (const auto hash : hashes) emit(hash);
        return axiom::Status{};
    };
}

void Conservation(const fs::path& root, std::vector<uint64_t> input, bool measure = true) {
    std::vector<uint64_t> actual;
    {
        struct Track {
            explicit Track(bool active) { live_maps = peak_maps = 0; track_maps = active; }
            ~Track() { track_maps = false; }
        } tracking(measure);
        ExternalHashPartitions groups(root.string(), kCapacity, kBlock);
        Require(groups.Prepare(input.size(), Source(input)).ok(), "prepare hash fixture");
        groups.Consume([&](uint64_t* hashes, size_t count) {
            Require(count > 0 && count <= kCapacity, "grouped batch exceeded existing capacity");
            actual.insert(actual.end(), hashes, hashes + count);
        });
        Require(groups.delivered_records() == input.size(), "grouping lost record accounting");
        if (measure) Require(live_maps == 0 && peak_maps <= kCapacity * sizeof(uint64_t),
                             "partition buffers exceeded the existing loan or survived consumption");
    }
    std::sort(input.begin(), input.end()); std::sort(actual.begin(), actual.end());
    Require(input == actual, "grouping changed full hashes or duplicate multiplicity");
    Empty(root);
}

void Failures(const fs::path& root, const std::vector<uint64_t>& input) {
    for (unsigned failure = 0; failure != 6; ++failure) {
        bool failed = false;
        {
            ExternalHashPartitions groups(root.string(), kCapacity, kBlock);
            if (failure == 0) {
                const auto status = groups.Prepare(input.size(), [&](const auto& emit) {
                    for (size_t i = 0; i < input.size() / 2; ++i) emit(input[i]);
                    return axiom::Status::IOError("injected source read failure");
                });
                Require(status.IsIOError(), "source status was changed");
                failed = true;
            } else {
                Require(groups.Prepare(input.size(), Source(input)).ok(), "prepare failure fixture");
                const axiom::storage::fs::directory_iterator files(root);
                Require(files.begin() != files.end(), "missing prepared scratch");
                const auto path = files.begin()->path().string();
                if (failure <= 3) {
                    const int fd = axiom::storage::open(path.c_str(), O_RDWR | O_CLOEXEC);
                    Require(fd >= 0, "open scratch for injected damage");
                    if (failure == 1) {
                        uint8_t byte;
                        Require(axiom::storage::pread(fd, &byte, 1, 53) == 1, "read damage target");
                        byte ^= 0x80;
                        Require(axiom::storage::pwrite(fd, &byte, 1, 53) == 1, "damage scratch checksum");
                    } else if (failure == 2)
                        Require(axiom::storage::ftruncate(fd, kBlock - 1) == 0, "truncate scratch");
                    else
                        Require(axiom::storage::unlink(path.c_str()) == 0, "remove scratch");
                    Require(axiom::storage::close(fd) == 0, "close injected scratch");
                }
                try {
                    groups.Consume([&](uint64_t*, size_t) {
                        if (failure == 4) throw std::runtime_error("injected insertion failure");
                    });
                    if (failure == 5) groups.Consume([](uint64_t*, size_t) {});
                } catch (const std::exception&) { failed = true; }
            }
        }
        Require(failed, "partition error was accepted");
        Empty(root);
    }
    // An exclusive-create refusal must never delete the pre-existing name.
    const auto occupied = root / ".route-0";
    const int fd = axiom::storage::open(occupied.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    Require(fd >= 0 && axiom::storage::write(fd, "keep", 4) == 4 &&
            axiom::storage::close(fd) == 0, "create occupied scratch fixture");
    bool refused = false;
    try {
        ExternalHashPartitions groups(root.string(), kCapacity, kBlock);
        const std::vector<uint64_t> repeated(kCapacity * 2, 0);
        (void)groups.Prepare(repeated.size(), Source(repeated));
    } catch (const std::system_error& error) { refused = error.code().value() == EEXIST; }
    Require(refused && axiom::storage::fs::file_size(occupied) == 4,
            "exclusive-create refusal removed another owner");
    Require(axiom::storage::unlink(occupied.c_str()) == 0, "remove owned fixture");
    Empty(root);
}

void Routing(const fs::path& root, const std::vector<uint64_t>& hashes) {
    using axiom::TRLMap;
    using Hll = axiom::TRLMapDistinctHashTestAccess;
    TRLMap::LevelConfig a; a.bitSpacePower = 16; a.lookaheadBits = 8;
    a.valueBits = 1; a.valueMin = 0; a.valueMax = 1;
    auto b = a; b.valueMin = 2; b.valueMax = 3;
    TRLMap reference(std::vector<TRLMap::LevelConfig>{a, b});
    TRLMap grouped(std::vector<TRLMap::LevelConfig>{a, b});
    std::vector<uint64_t> older;
    for (size_t i = 0; i < hashes.size(); i += 3) older.push_back(hashes[i]);
    auto copy = older;
    reference.PutHashBatch(copy.data(), copy.size(), 2);
    grouped.PutHashBatch(older.data(), older.size(), 2);
    reference.ArmDupWatch(0, 1); grouped.ArmDupWatch(0, 1);
    // Intentionally cross the 128-key sampler stride with irregular batches.
    for (size_t begin = 0; begin != hashes.size();) {
        const size_t count = std::min<size_t>(317, hashes.size() - begin);
        std::vector<uint64_t> batch(hashes.begin() + begin, hashes.begin() + begin + count);
        reference.PutHashBatch(batch.data(), count, 0);
        grouped.ObserveExternalHashBatch(hashes.data() + begin, count, 0);
        begin += count;
    }
    const auto before = grouped.GetDupEstimate(0);
    {
        ExternalHashPartitions partitions(root.string(), kCapacity, kBlock);
        Require(partitions.Prepare(hashes.size(), Source(hashes)).ok(), "prepare routing fixture");
        partitions.Consume([&](uint64_t* batch, size_t count) {
            grouped.PutObservedExternalHashBatch(batch, count, 0);
        });
    }
    const auto expected = reference.GetDupEstimate(0), actual = grouped.GetDupEstimate(0);
    Require(expected.samples != 0 && actual.samples == expected.samples &&
            actual.hits == expected.hits && actual.decoy_hits == expected.decoy_hits &&
            actual.samples == before.samples && actual.hits == before.hits &&
            actual.decoy_hits == before.decoy_hits,
            "grouping reordered or duplicated sampling observations");
    Require(Hll::Count(reference) == Hll::Count(grouped) &&
            Hll::Snapshot(reference) == Hll::Snapshot(grouped),
            "grouping changed cardinality observations");
    Require(grouped.GetLevelPackedEntryCount(0) == hashes.size() &&
            grouped.GetLevelPackedEntryCount(1) == reference.GetLevelPackedEntryCount(1),
            "grouping changed physical route multiplicity");
    for (const uint64_t hash : hashes) {
        auto wanted = reference.GetByHash(hash), got = grouped.GetByHash(hash);
        std::sort(wanted.begin(), wanted.end()); std::sort(got.begin(), got.end());
        Require(wanted == got, "grouping changed routing candidates");
    }
    grouped.SetInsertDeltaCap(16);
    Require(!grouped.CanGroupExternalHashInsertion(), "grouping bypassed configured delta");
    bool refused = false;
    try { grouped.PutObservedExternalHashBatch(copy.data(), 1, 0); }
    catch (const std::logic_error&) { refused = true; }
    Require(refused, "observed insertion silently bypassed delta");
    Empty(root);
}
}

int main() {
    const auto root = fs::temp_directory_path() / ("axiom-hash-partitions-" + std::to_string(getpid()));
    try {
        fs::create_directory(root);
        std::mt19937_64 random(0x1830a11);
        std::vector<uint64_t> hashes;
        for (size_t i = 0; i != kCapacity * 5 + 19; ++i) {
            hashes.push_back(random());
            if (i % 11 == 0) hashes.push_back(hashes.back());
        }
        Conservation(root, hashes);
        Conservation(root, std::vector<uint64_t>(kCapacity * 2 + 13, UINT64_MAX));
        auto skewed = hashes;
        for (auto& hash : skewed) hash &= (uint64_t{1} << 20) - 1;
        Conservation(root, std::move(skewed));
        Failures(root, hashes);
        Routing(root, hashes);
        // Exercise the same logical-file boundary used by the raw backend.
        // This 128 MiB prewritten pool is only a bounded correctness fixture.
        axiom::storage::Options storage;
        storage.backend = axiom::storage::Backend::PrewrittenFile;
        storage.path = (root / "pool").string();
        axiom::storage::CreatePrewrittenFile(storage.path, 128ull << 20);
        axiom::storage::FormatExisting(storage, storage.path);
        {
            const auto logical = root / "logical";
            axiom::storage::Mount mount(logical.string(), storage);
            axiom::storage::fs::create_directories(logical);
            Conservation(logical, hashes, false);
            Failures(logical, hashes);
            Require(mount.stats().files == 0, "pooled scratch retained catalog files");
        }
        fs::remove(root / "pool");
        fs::remove(root);
        std::cout << "PASS bounded import grouping, multiplicity, observers and failure cleanup\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        fs::remove_all(root);
        return 1;
    }
}
