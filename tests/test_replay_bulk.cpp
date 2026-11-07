#include "trl_map.h"
#include "replay_batch.h"
#include "bucket_metadata.h"
#include "run_generation.h"
#include "storage_io.h"
#include "metadata_sst_fixture.h"

#include <algorithm>
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <unistd.h>
#include <zstd.h>

namespace axiom {
struct TRLMapDistinctHashTestAccess {
    static constexpr unsigned kPrecision = TRLMap::kDistinctHllPrecision;
    using Registers = std::array<uint8_t, TRLMap::kDistinctHllRegisters>;
    static uint64_t Count(const TRLMap& map) {
        return map.distinct_hll_observations_.load(std::memory_order_relaxed);
    }
    static Registers Snapshot(const TRLMap& map) {
        Registers result{};
        for (size_t i = 0; i < result.size(); ++i)
            result[i] = map.distinct_hll_[i].load(std::memory_order_relaxed);
        return result;
    }
};
}

namespace {
// This fixture funds and expects the four validation decoders it was written
// for; the replay workspace ceiling, not the lane count, limits decoders.
constexpr size_t kValidationLanes = 4;
namespace io = axiom::storage;
// Four files exceed a complete production CPU batch. Full-width witnesses
// also cross the bulk input buffer and every decoder output boundary.
uint64_t kRecords = 0;
bool skew_population = false;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
// Capture the map's explicit sink: replacing cerr's streambuf cannot capture
// a logger that owns its output descriptor. Keep the sink alive through all
// map workers and echo records so assertion failures retain their evidence.
class ReplayLog final : public axiom::Logger {
public:
    ReplayLog() : Logger(axiom::LogLevel::Info) {}
    std::string str() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return text_;
    }
protected:
    axiom::Status Write(axiom::LogLevel, std::string_view, std::string_view message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        text_.append(message);
        std::cerr << message;
        if (message.empty() || message.back() != '\n') {
            text_.push_back('\n');
            std::cerr << '\n';
        }
        return {};
    }
private:
    mutable std::mutex mutex_;
    std::string text_;
};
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
    WriteMetadataFixtureSst((std::filesystem::path(directory) / (id + "-0000.sst")).string(), 1);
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
                 bool require_reuse = false, unsigned extra_precision = 0,
                 bool parallel_validation = false, size_t input_reader_lanes = 0) {
    // Numeric run IDs deliberately disagree with durable recency.
    WriteRun(directory, 0, 100);
    WriteRun(directory, 3, 500, derive_geometry ? 18 : 64);
    WriteRun(directory, 2, 900);
    WriteRun(directory, 5, 50); // Physical alternate of value-less bottom 4.
    const auto stale = std::filesystem::path(directory) / "bucket-replay-crash.tmp";
    Touch(stale);
    const std::vector<axiom::TRLMap::LevelConfig> levels{
        {18, static_cast<uint8_t>(wide ? 46 : 8 + extra_precision), 2, 0, 3},
        {19, static_cast<uint8_t>(wide ? 45 : 7 + extra_precision), 0, 4, 4}};
    const size_t pipeline = input_reader_lanes != 0 ?
        axiom::detail::ReplayBatchWorkspace::ParallelInputMemoryBytes(input_reader_lanes) :
        parallel_validation ? axiom::detail::ReplayBatchWorkspace::ValidationMemoryBytes(
            kValidationLanes) : 0;
    {
        ReplayLog replay_log;
        auto owned = std::make_unique<axiom::TRLMap>(
            levels, 1, directory, false, derive_geometry ? .05 : 0.0, 0, pipeline,
            axiom::DiagnosticContext(&replay_log));
        auto& map = *owned;
        Require(map.ReplaySucceeded(), "bulk replay rejected valid witnesses");
        Require(replay_log.failure_count() == 0, "replay diagnostic capture failed");
        const auto metric = [&](const std::string& label) {
            const auto at = replay_log.str().find(label);
            Require(at != std::string::npos, "replay capacity metric missing");
            return std::stoull(replay_log.str().substr(at + label.size()));
        };
        const std::string encoding = wide ? "wide" : extra_precision == 35 ? "hash" : "slot";
        Require(replay_log.str().find("record-encoding=" + encoding) != std::string::npos,
                "fixture did not exercise the intended replay representation");
        Require(metric("record-bytes=") == (wide ? 16 : 8),
                "slot materialization enlarged staging records");
        if (parallel_validation)
            Require(metric("validation-lanes=") == kValidationLanes,
                    "fixture did not exercise concurrent validation");
        Require(metric("batches=") == (4 * kRecords + metric("batch-records=") - 1) /
                metric("batch-records="), "input scheduling changed the derived full-batch boundaries");
        if (input_reader_lanes != 0)
            Require(metric("input-lanes=") == input_reader_lanes && metric("parallel-files=") > 0 &&
                    metric("boundary-files=") > 0, "fixture missed concurrent input across a batch boundary");
        Require(metric("presized-chunks=") > 0, "fixture did not presize any chunk");
        Require(metric("entry-allocations=") + metric("reused-chunks=") == metric("chunk-merges="),
                "replay allocation accounting does not conserve merges");
        // The boundary fixture ends only a few records past capacity, so
        // mean presizing may cover every final append. Dedicated wide/skew
        // fixtures require growth; all boundary fixtures still require trim.
        if (input_reader_lanes != 0)
            Require(metric("trimmed-chunks=") > 0, "boundary fixture did not exercise final trimming");
        if ((wide && input_reader_lanes == 0) || skew_population)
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
        using Hll = axiom::TRLMapDistinctHashTestAccess;
        Hll::Registers expected_registers{};
        for (uint64_t i = 0; i < kRecords; ++i) {
            const uint64_t hash = Hash(i);
            uint8_t rank = 1;
            for (unsigned bit = Hll::kPrecision;
                 bit < 64 && ((hash >> (63 - bit)) & 1u) == 0; ++bit) ++rank;
            auto& value = expected_registers[hash >> (64 - Hll::kPrecision)];
            value = std::max(value, rank);
        }
        // Every fixture includes the same full-width population; the repeated
        // and truncated witnesses cannot increase those register maxima.
        Require(Hll::Count(map) == 4 * kRecords && Hll::Snapshot(map) == expected_registers,
                "replay cardinality observations or censored-prefix registers changed");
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
    axiom::TRLMap corrupt(levels, 1, directory, false, derive_geometry ? .05 : 0.0, 0, pipeline);
    Require(!corrupt.ReplaySucceeded(), "corrupt witness accepted");
    Require(corrupt.GetLevelPackedEntryCount(0) == 0 && corrupt.GetLevelPackedEntryCount(1) == 0,
            "invalid replay published partial bulk routes");
}

void BoundBottomReplay(const std::filesystem::path& root) {
    for (uint64_t count : {uint64_t{0}, uint64_t{1}}) {
        const auto directory = root / ("bound-bottom-" + std::to_string(count));
        io::Mount mount(directory.string(), io::Options{});
        io::fs::create_directories(directory);
        kRecords = count;
        WriteRun(directory.string(), 5, 50);
        axiom::RunGeneration generation{5, 4, 50, 50, {{6, 50, 50}}};
        Require(!axiom::SaveRunGeneration(directory.string(), generation), "cannot save bottom binding");
        const std::vector<axiom::TRLMap::LevelConfig> levels{{12, 8, 0, 4, 4}};
        {
            axiom::TRLMap map(levels, 1, directory.string(), false);
            Require(map.ReplaySucceeded(), "valid zero-bit bottom binding rejected");
            Require(map.GetLevelPackedEntryCount(0) == count, "bound bottom route count changed");
            if (count) {
                const auto routes = map.GetByHash(Hash(0));
                Require(std::find(routes.begin(), routes.end(), 4) != routes.end(),
                        "bound bottom lost its stable routing identity");
            }
        }
        generation.route_value = 7;
        Require(!axiom::SaveRunGeneration(directory.string(), generation), "cannot save invalid binding fixture");
        axiom::TRLMap invalid(levels, 1, directory.string(), false);
        Require(!invalid.ReplaySucceeded() && invalid.GetLevelPackedEntryCount(0) == 0,
                "out-of-layout bottom binding accepted or published partial routes");
    }
}
}

int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-replay-bulk-XXXXXX";
    const char* root = ::mkdtemp(pattern);
    if (!root) return 1;
    try {
        ::setenv("AXIOM_TRLMAP_VALIDATE", "1", 1);
        if (argc == 2 && std::string(argv[1]) == "--bound-bottom") {
            BoundBottomReplay(root);
            std::cout << "PASS empty/live zero-bit bottom binding and invalid binding refusal\n";
            return 0;
        }
        const bool reuse_only = argc == 2 && std::string(argv[1]) == "--reuse-only";
        const bool parallel_input = argc == 2 && std::string(argv[1]) == "--parallel-input";
        Require(argc == 1 || reuse_only || parallel_input, "unknown replay fixture argument");
        {
            axiom::detail::ReplayWorkers workers;
            axiom::detail::ReplayBatchWorkspace workspace(workers);
            workspace.Prepare(0, 0, true);
            // End just past a full batch, so the last few witnesses must merge
            // into existing capacity. The full-width fallback crosses twice.
            kRecords = (workspace.capacity() + 3) / 4 + 3;
        }
        if (parallel_input) {
            const auto logical = std::filesystem::path(root) / "parallel-input";
            io::Mount mount(logical.string(), io::Options{});
            // Derive a separate correctness loan from two decoder
            // workspaces. Include its route allowance when finding the
            // smallest four-file population that crosses a full batch.
            for (unsigned representation = 0; representation != 3; ++representation) {
                const bool full_width = representation == 2;
                {
                    axiom::detail::ReplayWorkers workers;
                    axiom::detail::ReplayBatchWorkspace workspace(workers);
                    const size_t pipeline = workspace.ParallelInputMemoryBytes(2);
                    workspace.Prepare(pipeline, 0, !full_width);
                    kRecords = (workspace.capacity() + 3) / 4 + 3;
                    for (;;) {
                        workspace.Prepare(pipeline, 4 * kRecords, !full_width);
                        if (4 * kRecords > workspace.capacity()) break;
                        kRecords = (workspace.capacity() + 3) / 4 + 3;
                    }
                }
                const auto input = logical / ("parallel-input-" + std::to_string(representation));
                io::fs::create_directories(input);
                CheckReplay(input.string(), false, full_width, true,
                    representation == 1 ? 35 : 0, false, 2);
            }
            mount.sync();
        }
        for (bool pool : {false, true}) {
            if (parallel_input) break;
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
                    CheckReplay(directory.string(), derive, false, !derive, 0, derive);
                }
                const auto wide = logical / "wide";
                io::fs::create_directories(wide);
                CheckReplay(wide.string(), false, true, true);
                if (!pool && !reuse_only) {
                    // With two file bits and twenty global-slot bits, these
                    // geometries straddle the 64-bit tuple boundary. The wider
                    // tuple must retain the eight-byte hash fallback, while
                    // every hash prefix, alias and durable ordering survives.
                    for (unsigned extra : {34u, 35u}) {
                        const auto edge = logical / ("compact-edge-" + std::to_string(extra));
                        io::fs::create_directories(edge);
                        CheckReplay(edge.string(), false, false, true, extra);
                    }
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
