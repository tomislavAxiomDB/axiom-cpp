#include "run_generation.h"
#include "bucket_metadata.h"
#include "bucket_id_allocator.h"
#include "storage_io.h"
#include "metadata_sst_fixture.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <fcntl.h>
#include <unistd.h>

namespace {
using Path = std::filesystem::path;
namespace io = axiom::storage;
namespace fs = axiom::storage::fs;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::string Stem(uint16_t id) { return "bucket-" + std::to_string(id); }
void Touch(const Path& path) {
    if (path.extension() == ".sst") {
        WriteMetadataFixtureSst(path.string(), 1);
        return;
    }
    io::ofstream output(path, std::ios::binary);
    output.put('x');
    Require(bool(output), "cannot create fixture file");
}
Path Marker(const Path& dir, uint16_t id, uint64_t lo, uint64_t hi, uint64_t file_number = 0) {
    return dir / axiom::RunMarkerName(id, lo, hi, file_number);
}
axiom::RunGeneration Generation() {
    return {19, 12, 100, 299, {{12, 100, 199}, {7, 200, 299}}};
}
void Prepare(const Path& directory, bool commit) {
    fs::create_directories(directory);
    for (uint16_t id : {uint16_t{7}, uint16_t{12}, uint16_t{13}, uint16_t{120}}) {
        for (const char* suffix : {"-0000.sst", "-0000.trl", ".vpmeta", ".rmeta", ".csmeta",
                                   ".rdel-0000000000000001"})
            Touch(directory / (Stem(id) + suffix));
    }
    Touch(Marker(directory, 12, 100, 199));
    Touch(Marker(directory, 7, 200, 299));
    Touch(Marker(directory, 13, 1, 99));
    Touch(Marker(directory, 120, 300, 399)); // Same decimal prefix as input 12.
    axiom::BucketMetadata metadata;
    metadata.bucket_id = Stem(19);
    metadata.bucket_number = 19;
    metadata.sstable_ids = {0};
    metadata.valid_pages_bitmap = {1};
    axiom::ChunkEntry chunk;
    chunk.start_page_index = 0;
    chunk.end_page_index = 1;
    Require(axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &chunk.compressed_data),
            "cannot build fixture fence");
    metadata.chunks.push_back(std::move(chunk));
    Touch(directory / "bucket-19-0000.sst");
    Touch(directory / "bucket-19-0000.trl");
    Require(!metadata.save_runmeta_atomic(directory.string()), "cannot publish output metadata");
    Require(!axiom::SaveRunGeneration(directory.string(), Generation()), "cannot persist binding");
    if (commit) Touch(Marker(directory, 19, 100, 299));
}
void CheckKept(const Path& directory) {
    for (uint16_t id : {uint16_t{13}, uint16_t{120}})
        Require(fs::exists(directory / (Stem(id) + "-0000.sst")) &&
                fs::exists(directory / (Stem(id) + ".rdel-0000000000000001")),
                "recovery deleted an unrelated sibling or decimal-prefix neighbor");
    Require(fs::exists(directory / "bucket-19-0000.sst"), "recovery deleted output");
}
void CheckAuthority(const Path& root) {
    const Path uncommitted = root / "uncommitted";
    Prepare(uncommitted, false);
    Require(!axiom::RecoverRunGenerations(uncommitted.string()), "uncommitted recovery failed");
    Require(fs::exists(Marker(uncommitted, 12, 100, 199)) &&
            fs::exists(Marker(uncommitted, 7, 200, 299)) &&
            !fs::exists(uncommitted / "bucket-19.rbind"),
            "uncommitted output superseded an input");
    CheckKept(uncommitted);

    const Path committed = root / "committed";
    Prepare(committed, true);
    // Interrupted cleanup: metadata has been invalidated, but the marker and
    // payload survive. A second startup must finish this exact retirement.
    fs::remove(committed / "bucket-7.vpmeta");
    fs::remove(committed / "bucket-7.rmeta");
    Require(!axiom::RecoverRunGenerations(committed.string()) &&
            !axiom::RecoverRunGenerations(committed.string()), "recovery is not idempotent");
    for (uint16_t id : {uint16_t{7}, uint16_t{12}})
        Require(!fs::exists(committed / (Stem(id) + "-0000.sst")) &&
                !fs::exists(committed / (Stem(id) + ".rdel-0000000000000001")),
                "committed input survived retirement");
    Require(fs::exists(committed / "bucket-19.rbind"), "live route binding lost");
    CheckKept(committed);

    const Path reused = root / "reused";
    Prepare(reused, true);
    fs::rename(Marker(reused, 7, 200, 299), Marker(reused, 7, 1000, 1100));
    Require(!axiom::RecoverRunGenerations(reused.string()), "reused-ID recovery failed");
    Require(fs::exists(Marker(reused, 7, 1000, 1100)) &&
            fs::exists(reused / "bucket-7-0000.sst") &&
            fs::exists(reused / "bucket-7.rdel-0000000000000001") &&
            !fs::exists(reused / "bucket-12-0000.sst"),
            "retirement confused a reused ID with the old input incarnation");
    CheckKept(reused);
}
void CheckCorruption(const Path& root) {
    const Path directory = root / "corrupt";
    Prepare(directory, true);
    std::optional<axiom::RunGeneration> loaded;
    Require(!axiom::LoadRunGeneration(directory.string(), 19, loaded) && loaded &&
            loaded->route_value == 12 && loaded->inputs.size() == 2 && loaded->max_seq == 299,
            "binding round trip changed identity");
    const Path binding = directory / "bucket-19.rbind";
    {
        const int fd = io::open(binding.c_str(), O_RDWR);
        Require(fd >= 0, "cannot open corruption fixture");
        // Change min_seq while retaining the original checksum.
        Require(io::pwrite(fd, "\0", 1, 16) == 1 && io::close(fd) == 0,
                "cannot corrupt binding fixture");
    }
    Require(bool(axiom::RecoverRunGenerations(directory.string())) &&
            fs::exists(directory / "bucket-12-0000.sst"),
            "corrupt authority reclaimed a live source");
    Require(!axiom::SaveRunGeneration(directory.string(), Generation()), "cannot restore valid binding");
    const auto witness = directory / "bucket-19-0000.trl";
    fs::rename(witness, directory / "saved.trl");
    Require(bool(axiom::RecoverRunGenerations(directory.string())) &&
            fs::exists(directory / "bucket-12-0000.sst"),
            "unreplayable output reclaimed a live source");
    fs::rename(directory / "saved.trl", witness);
    {
        const int fd = io::open(binding.c_str(), O_RDWR);
        Require(fd >= 0 && io::ftruncate(fd, 12) == 0 && io::close(fd) == 0,
                "cannot truncate binding fixture");
    }
    Require(bool(axiom::LoadRunGeneration(directory.string(), 19, loaded)) && !loaded,
            "truncated authority loaded");
    Require(!axiom::SaveRunGeneration(directory.string(), Generation()), "cannot restore truncated binding");
    auto invalid = Generation();
    invalid.inputs.push_back(invalid.inputs.front());
    Require(bool(axiom::SaveRunGeneration(directory.string(), invalid)), "duplicate input accepted");
    invalid = Generation();
    invalid.min_seq = 0;
    Require(bool(axiom::SaveRunGeneration(directory.string(), invalid)), "incorrect sequence union accepted");
    invalid = Generation();
    invalid.inputs.front().physical = invalid.physical;
    Require(bool(axiom::SaveRunGeneration(directory.string(), invalid)), "self-retirement accepted");
    Require(!axiom::LoadRunGeneration(directory.string(), 18, loaded) && !loaded,
            "ordinary run without a binding did not retain compatibility");
    Require(!axiom::RecoverRunGenerations(directory.string()), "valid recovery after repair failed");
    CheckKept(directory);
}

void PreparePhysical(const Path& directory) {
    Prepare(directory, true);
    auto generation = Generation();
    generation.file_number = 103;
    generation.inputs[0].file_number = 100;
    generation.inputs[1].file_number = 101;
    for (const auto& run : {axiom::RunGenerationInput{19, 100, 299, 103},
                           generation.inputs[0], generation.inputs[1]}) {
        const std::string old_stem = Stem(run.physical);
        const std::string new_stem = axiom::PhysicalRunStem(old_stem, run.file_number);
        for (const char* suffix : {"-0000.sst", "-0000.trl"})
            fs::rename(directory / (old_stem + suffix), directory / (new_stem + suffix));
        fs::rename(Marker(directory, run.physical, run.min_seq, run.max_seq),
                   Marker(directory, run.physical, run.min_seq, run.max_seq, run.file_number));
    }
    // Load the legacy metadata before changing its authoritative file name.
    fs::rename(directory / "bucket-19-f0000000000000067-0000.sst",
               directory / "bucket-19-0000.sst");
    axiom::BucketMetadata metadata;
    Require(!metadata.load_from_disk(directory.string(), "bucket-19"), "load legacy output metadata");
    fs::rename(directory / "bucket-19-0000.sst",
               directory / "bucket-19-f0000000000000067-0000.sst");
    metadata.file_number = 103;
    Require(!metadata.save_runmeta_atomic(directory.string()), "save physical output metadata");
    Require(!axiom::SaveRunGeneration(directory.string(), generation), "save physical binding");
    std::optional<axiom::RunGeneration> loaded;
    Require(!axiom::LoadRunGeneration(directory.string(), 19, loaded) && loaded &&
            loaded->file_number == 103 && loaded->inputs[0].file_number == 100 &&
            loaded->inputs[1].file_number == 101, "physical binding lost file numbers");
}

void CheckPhysicalIdentity(const Path& root) {
    const Path reused = root / "physical-reused";
    PreparePhysical(reused);
    // Same routing slot AND sequence range, but a later physical incarnation.
    // This is possible when data is recompacted without new writes.
    fs::rename(Marker(reused, 7, 200, 299, 101), Marker(reused, 7, 200, 299, 104));
    for (const char* suffix : {"-0000.sst", "-0000.trl"})
        fs::rename(reused / ("bucket-7-f0000000000000065" + std::string(suffix)),
                   reused / ("bucket-7-f0000000000000068" + std::string(suffix)));
    // Input metadata can be absent during an interrupted retirement. The
    // marker's physical identity must remain sufficient to finish its cleanup.
    fs::remove(reused / "bucket-12.rmeta");
    fs::remove(reused / "bucket-12.vpmeta");
    Require(!axiom::RecoverRunGenerations(reused.string()) &&
            !axiom::RecoverRunGenerations(reused.string()), "physical recovery not idempotent");
    Require(fs::exists(Marker(reused, 7, 200, 299, 104)) &&
            fs::exists(reused / "bucket-7-f0000000000000068-0000.sst") &&
            fs::exists(reused / "bucket-7-f0000000000000068-0000.trl") &&
            !fs::exists(reused / "bucket-12-f0000000000000064-0000.sst") &&
            !fs::exists(Marker(reused, 12, 100, 199, 100)),
            "same-sequence routing ID reuse confused physical incarnations");

    const Path mismatch = root / "physical-mismatch";
    PreparePhysical(mismatch);
    fs::rename(Marker(mismatch, 19, 100, 299, 103), Marker(mismatch, 19, 100, 299, 105));
    Require(bool(axiom::RecoverRunGenerations(mismatch.string())) &&
            fs::exists(mismatch / "bucket-12-f0000000000000064-0000.sst"),
            "output identity mismatch reclaimed an input");
    fs::rename(Marker(mismatch, 19, 100, 299, 105), Marker(mismatch, 19, 100, 299, 103));
    auto wrong = Generation();
    wrong.file_number = 103;
    wrong.inputs[0].file_number = UINT64_MAX;
    Require(bool(axiom::SaveRunGeneration(mismatch.string(), wrong)), "exhausted input number accepted");
    wrong = Generation();
    wrong.file_number = UINT64_MAX;
    Require(bool(axiom::SaveRunGeneration(mismatch.string(), wrong)), "exhausted output number accepted");
    Require(!axiom::RecoverRunGenerations(mismatch.string()), "repaired physical marker not recoverable");

    const auto parsed = axiom::ParseRunMarker(axiom::RunMarkerName(65535, 0, UINT64_MAX, 104));
    Require(parsed && parsed->bucket == 65535 && parsed->max_seq == UINT64_MAX &&
            parsed->file_number == 104 &&
            axiom::ParsePhysicalFileNumber(axiom::RunMarkerName(7, 0, 0, 104)) == 104,
            "physical marker round trip changed identity");
    for (const char* malformed : {"bucket-7-2-1.marker", "bucket-7-0-1x.marker",
         "bucket-7-0-1.f0000000000000000.marker", "bucket-7-0-1.f1.marker",
         "bucket-4294967296-0-1.marker", "bucket-7-0-1.f0000000000000001junk.marker"})
        Require(!axiom::ParseRunMarker(malformed), "malformed marker accepted");
}

void CheckDetachedGeneration(const Path& root) {
    const Path path = root / "detached";
    fs::create_directories(path);
    const std::vector<std::pair<uint32_t, uint32_t>> tiers{{0, 7}, {8, 9}, {10, 11}};
    axiom::BucketIdAllocator ids(path.string(), 11, tiers);
    std::error_code error;
    for (uint16_t id : {uint16_t{10}, uint16_t{11}}) {
        Touch(path / (Stem(id) + ".vpmeta"));
        Require(ids.RegisterCompactedRun(id, id, id, error), "cannot register full tier fixture");
    }
    Require(ids.AllocateRunGeneration(2, 10, error).empty() &&
            error == std::errc::resource_unavailable_try_again,
            "ordinary generation unexpectedly widened its physical range");
    const auto output = ids.AllocateRunGeneration(2, 10, error, true);
    const auto physical = ids.ParseBucketId(output);
    Require(!error && physical == UINT16_MAX - 1u && ids.RouteValue(physical) == 10 &&
            ids.TierOfBucket(physical) == 2 && ids.TierRange(2) == tiers.back(),
            "detached reservation changed routing geometry or lost its binding");
    Require(ids.AddTier(UINT16_MAX - 11u) == UINT32_MAX && ids.NumTiers() == 3,
            "layout expansion overlapped a pending physical generation");
    Require(!ids.RegisterCompactedRun(physical, 10, 11, error),
            "detached output registered without durable authority");
    axiom::RunGeneration generation{static_cast<uint16_t>(physical), 10, 10, 11,
                                    {{10, 10, 10}, {11, 11, 11}}};
    Require(!axiom::SaveRunGeneration(path.string(), generation), "cannot persist detached binding");
    axiom::BucketMetadata metadata;
    metadata.bucket_id = output; metadata.bucket_number = physical;
    metadata.sstable_ids = {0}; metadata.valid_pages_bitmap = {1};
    axiom::ChunkEntry chunk; chunk.start_page_index = 0; chunk.end_page_index = 1;
    Require(axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &chunk.compressed_data),
            "cannot build detached fixture fence");
    metadata.chunks.push_back(std::move(chunk));
    Touch(path / (output + "-0000.sst")); Touch(path / (output + "-0000.trl"));
    Require(!metadata.save_runmeta_atomic(path.string()), "cannot publish detached metadata");
    Require(!ids.RegisterCompactedRun(physical, 10, 11, error, true, 11),
            "detached output registered under a different route");
    Require(ids.RegisterCompactedRun(physical, 10, 11, error, true, 10),
            "cannot commit detached generation");
    Require(ids.AddTier(UINT16_MAX - 11u) == UINT32_MAX,
            "layout expansion overlapped a live physical generation");

    // Crash after replacement commit, before old-file retirement. Recover the
    // exact inputs and the existing route without adding a logical level/slot.
    axiom::BucketIdAllocator recovered(path.string(), 11, tiers);
    Require(recovered.Load(error) && recovered.GetPhysicalRunCountInTier(2) == 1 &&
            recovered.GetLogicalRunCountInTier(2) == 1 &&
            recovered.GetCompleteRunsInTier(2).front().id == physical &&
            recovered.RouteValue(physical) == 10 && recovered.TierOfBucket(physical) == 2 &&
            recovered.ParseBucketId(output) == physical && recovered.NumTiers() == 3,
            "detached generation failed recovery or scheduling membership");
    const auto sibling = recovered.AllocateBucketInTier(2, error, 2);
    Require(sibling == "bucket-11", "replacement consumed the remaining logical slot");
    recovered.ReleaseBucket(11);
    const auto second = recovered.AllocateRunGeneration(2, 10, error, true);
    Require(recovered.ParseBucketId(second) == physical - 1u,
            "replacement reused the live generation pathname");
    recovered.ReleaseBucket(physical - 1u);
    Require(recovered.AllocateRunGeneration(2, 10, error, true) == second,
            "abandoned detached reservation leaked its identity");
    recovered.ReleaseBucket(physical - 1u);
    for (const char* invalid : {"bucket-65535", "bucket-1junk", "bucket--1", "bucket-+1"})
        Require(recovered.ParseBucketId(invalid) == UINT32_MAX, "invalid physical identity parsed");
    Touch(Marker(path, static_cast<uint16_t>(physical - 2u), 20, 20));
    Require(!recovered.Load(error) && error == std::errc::state_not_recoverable,
            "unknown detached marker was silently omitted");
    fs::remove(Marker(path, static_cast<uint16_t>(physical - 2u), 20, 20));
    Require(recovered.Load(error), "repaired detached generation failed recovery");
}
} // namespace

int main() {
    std::string temporary = (std::filesystem::temp_directory_path() / "axiom-run-generation-XXXXXX").string();
    char* created = ::mkdtemp(temporary.data());
    if (!created) return 1;
    const Path root(created);
    try {
        CheckAuthority(root);
        CheckCorruption(root);
        CheckPhysicalIdentity(root);
        CheckDetachedGeneration(root);
        // Same logical-file backend and durability boundaries as the raw 5B
        // runs, using only this test's private prewritten backing file.
        const auto backing = root / "pool", logical = root / "logical";
        io::CreatePrewrittenFile(backing.string(), 512ull << 20);
        const io::Options options{io::Backend::PrewrittenFile, backing.string()};
        {
            io::Mount mount(logical.string(), options);
            CheckAuthority(logical);
            CheckCorruption(logical);
            CheckPhysicalIdentity(logical);
            CheckDetachedGeneration(logical);
            mount.sync();
        }
        Require(!std::filesystem::exists(logical), "pool fixture escaped to host files");
        {
            io::Mount mount(logical.string(), options);
            for (const char* name : {"committed", "reused", "corrupt"}) {
                const auto directory = logical / name;
                Require(!axiom::RecoverRunGenerations(directory.string()),
                        "pool generation did not survive remount");
                CheckKept(directory);
            }
            for (const char* name : {"physical-reused", "physical-mismatch"})
                Require(!axiom::RecoverRunGenerations((logical / name).string()),
                        "physical identities did not survive pool remount");
        }
    }
    catch (const std::exception& error) {
        std::cerr << "run generation: " << error.what() << '\n';
        return 1;
    }
    std::cout << "retained fixture " << root << '\n';
    std::cout << "generation authority preserves commit order, replay witnesses, "
                 "exact incarnation, corruption refusal and idempotent cleanup\n";
}
