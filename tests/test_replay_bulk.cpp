#include "trl_map.h"
#include "replay_batch.h"
#include "bucket_metadata.h"
#include "run_generation.h"
#include "storage_io.h"

#include <algorithm>
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <sstream>
#include <unistd.h>
#include <zstd.h>

namespace {
namespace io = axiom::storage;
// Four files exceed a complete production CPU batch. Full-width witnesses
// also cross the bulk input buffer and every decoder output boundary.
uint64_t kRecords = 0;
bool skew_population = false;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
uint64_t Hash(uint64_t ordinal) {
    uint64_t value = ordinal + UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    value ^= value >> 31;
    // Deliberately violate the uniform-population prediction in one fixture.
    // Concentrate a quarter of entries into sixteen times fewer chunks.
    return skew_population && ordinal % 4 == 0 ? value >> 4 : value;
}
void Touch(const std::filesystem::path& path) {
    io::ofstream output(path, std::ios::binary);
    output.put('x');
    Require(bool(output), "cannot create replay fixture file");
}
void WriteRun(const std::string& directory, uint16_t bucket, uint64_t sequence,
              unsigned known_bits = 64) {
    const std::string id = "bucket-" + std::to_string(bucket);
    axiom::BucketMetadata metadata;
    metadata.bucket_id = id;
    metadata.bucket_number = bucket;
    metadata.sstable_ids = {0};
    metadata.valid_pages_bitmap = {1};
    axiom::ChunkEntry chunk;
    chunk.start_page_index = 0; chunk.end_page_index = 1;
    Require(axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &chunk.compressed_data),
            "cannot build replay fixture fence");
    metadata.chunks.push_back(std::move(chunk));
    Touch(std::filesystem::path(directory) / (id + "-0000.sst"));
    Require(!metadata.save_runmeta_atomic(directory), "cannot save replay fixture metadata");
    Touch(std::filesystem::path(directory) / axiom::RunMarkerName(bucket, sequence, sequence));
    const size_t width = (known_bits + 7) / 8;
    std::vector<uint8_t> bytes(kRecords * (1 + width));
    for (uint64_t i = 0; i < kRecords; ++i) {
        const uint64_t prefix = known_bits == 64 ? Hash(i) : Hash(i) >> (64 - known_bits);
        const size_t offset = i * (1 + width);
        bytes[offset] = static_cast<uint8_t>(known_bits);
        for (size_t j = 0; j < width; ++j)
            bytes[offset + 1 + j] = static_cast<uint8_t>(prefix >> (j * 8));
    }
    std::vector<uint8_t> compressed(ZSTD_compressBound(bytes.size()));
    const size_t size = ZSTD_compress(compressed.data(), compressed.size(), bytes.data(), bytes.size(), 1);
    Require(!ZSTD_isError(size), "cannot compress replay fixture witnesses");
    io::ofstream output(std::filesystem::path(directory) / (id + "-0000.trl"), std::ios::binary);
    output.write(reinterpret_cast<const char*>(compressed.data()), size);
    Require(bool(output), "cannot write replay fixture witnesses");
}

void CheckReplay(const std::string& directory, bool derive_geometry, bool wide = false,
                 bool require_reuse = false) {
    // Numeric run IDs deliberately disagree with durable recency.
    WriteRun(directory, 0, 100);
    WriteRun(directory, 3, 500, derive_geometry ? 18 : 64);
    WriteRun(directory, 2, 900);
    WriteRun(directory, 5, 50); // Physical alternate of value-less bottom 4.
    const auto stale = std::filesystem::path(directory) / "bucket-replay-crash.tmp";
    Touch(stale);
    const std::vector<axiom::TRLMap::LevelConfig> levels{
        {18, static_cast<uint8_t>(wide ? 46 : 8), 2, 0, 3},
        {19, static_cast<uint8_t>(wide ? 45 : 7), 0, 4, 4}};
    {
        std::ostringstream replay_log;
        const auto previous = std::cerr.rdbuf(replay_log.rdbuf());
        std::unique_ptr<axiom::TRLMap> owned;
        try {
            owned = std::make_unique<axiom::TRLMap>(
                levels, 1, directory, false, derive_geometry ? .05 : 0.0);
        } catch (...) {
            std::cerr.rdbuf(previous);
            std::cerr << replay_log.str();
            throw;
        }
        std::cerr.rdbuf(previous);
        std::cerr << replay_log.str();
        auto& map = *owned;
        Require(map.ReplaySucceeded(), "bulk replay rejected valid witnesses");
        const auto metric = [&](const std::string& label) {
            const auto at = replay_log.str().find(label);
            Require(at != std::string::npos, "replay capacity metric missing");
            return std::stoull(replay_log.str().substr(at + label.size()));
        };
        Require(metric("presized-chunks=") > 0, "fixture did not presize any chunk");
        Require(metric("entry-allocations=") + metric("reused-chunks=") == metric("chunk-merges="),
                "replay allocation accounting does not conserve merges");
        if (wide || skew_population)
            Require(metric("grown-chunks=") > 0 && metric("trimmed-chunks=") > 0,
                    "fixture did not exercise both growth and final trimming");
        if (require_reuse) {
            const std::string label = "reused-chunks=";
            const auto at = replay_log.str().find(label);
            Require(at != std::string::npos &&
                    std::stoull(replay_log.str().substr(at + label.size())) != 0,
                    "fixture did not exercise allocation reuse");
        }
        Require(map.GetLevelPackedEntryCount(0) == 3 * kRecords &&
                map.GetLevelPackedEntryCount(1) == kRecords, "route multiplicity changed");
        for (uint64_t i = 0; i < kRecords; i += skew_population ? 1009 : 1) {
            const auto candidates = map.GetByHash(Hash(i));
            const auto newest = std::find(candidates.begin(), candidates.end(), 2);
            const auto middle = std::find(candidates.begin(), candidates.end(), 3);
            const auto oldest = std::find(candidates.begin(), candidates.end(), 0);
            Require(newest != candidates.end() && middle != candidates.end() &&
                    oldest != candidates.end() && newest < middle && middle < oldest,
                    "witness missing or recycled-ID alias recency reversed");
            Require(std::find(candidates.begin(), candidates.end(), 4) != candidates.end(),
                    "value-less bottom physical route was lost");
        }
        Require(!io::fs::exists(stale), "crashed scratch survived replay");
        for (const auto& entry : io::fs::directory_iterator(directory))
            Require(entry.path().extension() != ".tmp", "successful replay retained scratch");
    }
    Touch(std::filesystem::path(directory) / "bucket-2-0000.trl");
    axiom::TRLMap corrupt(levels, 1, directory, false, derive_geometry ? .05 : 0.0);
    Require(!corrupt.ReplaySucceeded(), "corrupt witness accepted");
    Require(corrupt.GetLevelPackedEntryCount(0) == 0 && corrupt.GetLevelPackedEntryCount(1) == 0,
            "invalid replay published partial bulk routes");
}
}

int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-replay-bulk-XXXXXX";
    const char* root = ::mkdtemp(pattern);
    if (!root) return 1;
    try {
        ::setenv("AXIOM_TRLMAP_VALIDATE", "1", 1);
        const bool reuse_only = argc == 2 && std::string(argv[1]) == "--reuse-only";
        Require(argc == 1 || reuse_only, "unknown replay fixture argument");
        {
            axiom::detail::ReplayWorkers workers;
            axiom::detail::ReplayBatchWorkspace workspace(workers);
            workspace.Prepare(0, 0, true);
            // End just past a full batch, so the last few witnesses must merge
            // into existing capacity. The full-width fallback crosses twice.
            kRecords = (workspace.capacity() + 3) / 4 + 3;
        }
        for (bool pool : {false, true}) {
            if (reuse_only && pool) continue;
            const auto logical = std::filesystem::path(root) / (pool ? "logical" : "directory");
            io::Options options;
            if (pool) {
                const auto backing = std::filesystem::path(root) / "pool";
                io::CreatePrewrittenFile(backing.string(), 512ull << 20);
                options = {io::Backend::PrewrittenFile, backing.string()};
            }
            {
                io::Mount mount(logical.string(), options);
                for (bool derive : {false, true}) {
                    if (reuse_only && derive) continue;
                    const auto directory = logical / (derive ? "derived" : "fixed");
                    io::fs::create_directories(directory);
                    CheckReplay(directory.string(), derive, false, !derive);
                }
                const auto wide = logical / "wide";
                io::fs::create_directories(wide);
                CheckReplay(wide.string(), false, true, true);
                if (!pool && !reuse_only) {
                    const auto skew = logical / "skew";
                    io::fs::create_directories(skew);
                    skew_population = true;
                    // The full-width representation crosses three batches;
                    // the compact one leaves only fifteen final records and
                    // need not cross any growth class even with skew.
                    CheckReplay(skew.string(), false, true, true);
                    skew_population = false;
                }
                mount.sync();
            }
            if (pool) Require(!std::filesystem::exists(logical), "scratch escaped the pool backend");
        }
        std::filesystem::remove_all(root);
        std::cout << "PASS bulk replay: routes, recency, truncated witnesses and corruption\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
