#include "run_generation.h"
#include "bucket_metadata.h"
#include "storage_io.h"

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
    io::ofstream output(path, std::ios::binary);
    output.put('x');
    Require(bool(output), "cannot create fixture file");
}
Path Marker(const Path& dir, uint16_t id, uint64_t lo, uint64_t hi) {
    return dir / (Stem(id) + '-' + std::to_string(lo) + '-' + std::to_string(hi) + ".marker");
}
axiom::RunGeneration Generation() {
    return {19, 12, 100, 299, {{12, 100, 199}, {7, 200, 299}}};
}
void Prepare(const Path& directory, bool commit) {
    fs::create_directories(directory);
    for (uint16_t id : {uint16_t{7}, uint16_t{12}, uint16_t{13}, uint16_t{120}}) {
        for (const char* suffix : {"-0000.sst", "-0000.trl", ".vpmeta", ".rmeta", ".csmeta"})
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
        Require(fs::exists(directory / (Stem(id) + "-0000.sst")),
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
        Require(!fs::exists(committed / (Stem(id) + "-0000.sst")),
                "committed input survived retirement");
    Require(fs::exists(committed / "bucket-19.rbind"), "live route binding lost");
    CheckKept(committed);

    const Path reused = root / "reused";
    Prepare(reused, true);
    fs::rename(Marker(reused, 7, 200, 299), Marker(reused, 7, 1000, 1100));
    Require(!axiom::RecoverRunGenerations(reused.string()), "reused-ID recovery failed");
    Require(fs::exists(Marker(reused, 7, 1000, 1100)) &&
            fs::exists(reused / "bucket-7-0000.sst") &&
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
} // namespace

int main() {
    std::string temporary = (std::filesystem::temp_directory_path() / "axiom-run-generation-XXXXXX").string();
    char* created = ::mkdtemp(temporary.data());
    if (!created) return 1;
    const Path root(created);
    struct Cleanup {
        Path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{root};
    try {
        CheckAuthority(root);
        CheckCorruption(root);
        // Same logical-file backend and durability boundaries as the raw 5B
        // runs, using only this test's private prewritten backing file.
        const auto backing = root / "pool", logical = root / "logical";
        io::CreatePrewrittenFile(backing.string(), 512ull << 20);
        const io::Options options{io::Backend::PrewrittenFile, backing.string()};
        {
            io::Mount mount(logical.string(), options);
            CheckAuthority(logical);
            CheckCorruption(logical);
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
        }
    }
    catch (const std::exception& error) {
        std::cerr << "run generation: " << error.what() << '\n';
        return 1;
    }
    std::cout << "generation authority preserves commit order, replay witnesses, "
                 "exact incarnation, corruption refusal and idempotent cleanup\n";
}
