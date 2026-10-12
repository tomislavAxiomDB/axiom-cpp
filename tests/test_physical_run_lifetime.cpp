#include "physical_run_lifetime.h"
#include "physical_run_files.h"
#include "storage_io.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace {
namespace io = axiom::storage;
namespace fs = axiom::storage::fs;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Check(const std::string& directory, uint64_t number) {
    fs::create_directories(directory);
    auto stats = std::make_shared<axiom::PhysicalFileStats>();
    unsigned invalidations = 0;
    auto files = std::allocate_shared<axiom::PhysicalRunFiles>(
        axiom::TrackedHeapAllocator<axiom::PhysicalRunFiles, axiom::TrackedHeapTag::kPhysicalFiles>{},
        directory, "bucket-7", number, stats, [&](uint64_t) { ++invalidations; });
    const auto path = [&](uint64_t id, uint64_t file_number) {
        return axiom::SstablePath(directory, "bucket-7", id, file_number);
    };
    for (uint64_t id = 0; id < 3; ++id) {
        io::ofstream(path(id, number), std::ios::binary).write("data", 4);
        std::string witness = path(id, number);
        witness.replace(witness.size() - 4, 4, ".trl");
        io::ofstream(witness, std::ios::binary).write("route", 5);
    }
    auto original = files->Pin(0, 2);
    auto suffix = files->Pin(1, 2);
    Require(!files->RetirePath(path(0, number)), "cannot retire prefix");
    Require(fs::exists(path(0, number)) && stats->obsolete_bytes == 9 &&
            stats->obsolete_sstables == 1 && invalidations == 0, "held view did not pin prefix");
    Require(!files->Retire(0) && stats->obsolete_sstables == 1, "duplicate retirement was charged twice");
    // A reader may hand a metadata lease to another thread. Its release must
    // reclaim exactly the prefix even while a current suffix view remains.
    std::thread release([view = std::move(original)]() mutable { view.reset(); });
    release.join();
    Require(!fs::exists(path(0, number)) && fs::exists(path(1, number)) &&
            stats->obsolete_bytes == 0 && invalidations == 1, "suffix retained obsolete prefix");
    const uint64_t next = number + 1;
    io::ofstream(path(1, next), std::ios::binary).write("new", 3);
    Require(bool(files->RetirePath(path(1, next))) && fs::exists(path(1, next)),
            "old owner accepted a new incarnation");
    Require(!files->Retire(1) && !files->Retire(2), "cannot retire terminal files");
    Require(stats->obsolete_sstables == 2 && stats->obsolete_bytes == 18 &&
            fs::exists(path(1, number)), "held suffix did not retain terminal files");
    std::weak_ptr<axiom::PhysicalRunFiles> weak = files;
    files.reset();
    Require(!weak.expired(), "run owner died before its view");
    suffix.reset();
    Require(weak.expired() && !fs::exists(path(1, number)) && !fs::exists(path(2, number)) &&
            fs::exists(path(1, next)) && stats->obsolete_bytes == 0 &&
            stats->obsolete_sstables == 0 && stats->reclaimed_sstables == 3 &&
            stats->reclamation_errors == 0 && invalidations == 3,
            "terminal release reclaimed a new incarnation or retained old files");
}

void ExceptionalRetirement(const std::string& directory) {
    fs::create_directories(directory);
    auto stats = std::make_shared<axiom::PhysicalFileStats>();
    bool fail = true;
    auto files = std::make_shared<axiom::PhysicalRunFiles>(directory, "bucket-8", 700, stats,
        [&](uint64_t id) {
            if (id == 1 && fail) { fail = false; throw std::bad_alloc(); }
        });
    const auto path = [&](uint64_t id) { return axiom::SstablePath(directory, "bucket-8", id, 700); };
    for (uint64_t id = 0; id < 3; ++id)
        io::ofstream(path(id), std::ios::binary).write("data", 4);
    auto view = files->Pin(0, 2);
    for (uint64_t id = 0; id < 3; ++id) Require(!files->Retire(id), "exception fixture retirement failed");
    view.reset();
    Require(!fs::exists(path(0)) && fs::exists(path(1)) && fs::exists(path(2)) &&
            stats->obsolete_sstables == 2 && stats->obsolete_bytes == 8 &&
            stats->reclaimed_sstables == 1 && stats->reclamation_errors == 1,
            "partial reclamation exception lost its retry list or accounting");
    files.reset();
    Require(!fs::exists(path(1)) && !fs::exists(path(2)) && stats->obsolete_sstables == 0 &&
            stats->obsolete_bytes == 0 && stats->reclaimed_sstables == 3,
            "reclamation retry charged an already removed file twice");

    fail = true;
    files = std::make_shared<axiom::PhysicalRunFiles>(directory, "bucket-8", 700, stats,
        [&](uint64_t) { if (fail) { fail = false; throw std::bad_alloc(); } });
    io::ofstream(path(1), std::ios::binary).write("retry", 5);
    bool rejected = false;
    try { files->Retire(1); } catch (const std::bad_alloc&) { rejected = true; }
    Require(rejected && fs::exists(path(1)) && stats->obsolete_sstables == 1 &&
            stats->obsolete_bytes == 5, "immediate retirement exception lost ownership");
    Require(!files->Retire(1) && !fs::exists(path(1)) && stats->obsolete_sstables == 0 &&
            stats->obsolete_bytes == 0 && stats->reclaimed_sstables == 4,
            "immediate retirement retry failed or charged twice");
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-file-lifetime-" + std::to_string(getpid()));
    const auto before = axiom::GetTrackedHeapSnapshot().Get(axiom::TrackedHeapTag::kPhysicalFiles);
    try {
        Check((root / "legacy").string(), 0);
        Check((root / "modern").string(), UINT64_C(0x10000000007));
        ExceptionalRetirement((root / "exceptions").string());
        const auto backing = root / "pool", logical = root / "logical";
        io::CreatePrewrittenFile(backing.string(), 128ull << 20);
        const io::Options options{io::Backend::PrewrittenFile, backing.string()};
        {
            io::Mount mount(logical.string(), options);
            Check((logical / "legacy").string(), 0);
            Check((logical / "modern").string(), 100);
            ExceptionalRetirement((logical / "exceptions").string());
            mount.sync();
        }
        {
            io::Mount mount(logical.string(), options);
            Require(!fs::exists(axiom::SstablePath((logical / "modern").string(), "bucket-7", 1, 100)) &&
                    fs::exists(axiom::SstablePath((logical / "modern").string(), "bucket-7", 1, 101)),
                    "remount lost physical retirement order");
        }
        const auto after = axiom::GetTrackedHeapSnapshot().Get(axiom::TrackedHeapTag::kPhysicalFiles);
        Require(after.current_allocations == before.current_allocations &&
                after.current_chunk_bytes == before.current_chunk_bytes, "file lifetime leaked heap ownership");
        std::cout << "PASS physical lifetime: held views, prefix/terminal retirement, reuse, bytes, both backends\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
