#include "sep_compress.h"   // separator-stream codec knob (read-path Huffman table cost)
#include "compaction.h"
#include <pthread.h>
#include "sorted_run_reader.h"
#include "bucket_metadata.h"
#include "bucket_id_allocator.h"
#include "varint.h"
#include "trl_map.h"
#include "async_page_writer.h"
#include "io_account.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <system_error>
#include <cerrno>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>
#include <atomic>
#include <zstd.h>

namespace axiom {

namespace {

constexpr size_t kPageSize = 4096;

// Reuse same validation as flush: pages_before_flush constraints
bool ValidateFlushParams(size_t pages_before_flush, std::error_code& error) {
    if (pages_before_flush == 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if (pages_before_flush > 16384) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if ((pages_before_flush & (pages_before_flush - 1)) != 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if ((pages_before_flush % 8) != 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if ((16384 % pages_before_flush) != 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    return true;
}

uint16_t BucketIdToNumber(const std::string& bucket_id) {
    size_t dash_pos = bucket_id.find('-');
    if (dash_pos == std::string::npos) return 0;
    try {
        return static_cast<uint16_t>(std::stoull(bucket_id.substr(dash_pos + 1)));
    } catch (...) {
        return 0;
    }
}

// Unlink an SST file and its associated .trl file (same path with .sst replaced by .trl).
void UnlinkSstAndTrl(const std::string& sst_path) {
    std::error_code ec;
    std::filesystem::remove(sst_path, ec);
    if (sst_path.size() >= 4 && sst_path.compare(sst_path.size() - 4, 4, ".sst") == 0) {
        std::string trl_path = sst_path.substr(0, sst_path.size() - 4) + ".trl";
        std::filesystem::remove(trl_path, ec);
    }
}

// Discover SST paths for a bucket: scan data_directory for bucket_id-*.sst, sort by hex id
bool DiscoverRunPaths(const std::string& data_directory,
                      const std::string& bucket_id,
                      std::vector<std::string>& sst_paths,
                      std::string& vpmeta_path,
                      std::error_code& error) {
    sst_paths.clear();
    vpmeta_path = data_directory + "/" + bucket_id + ".vpmeta";
    std::error_code ec;
    if (!std::filesystem::exists(vpmeta_path, ec)) {
        error = std::make_error_code(std::errc::no_such_file_or_directory);
        return false;
    }
    std::vector<std::pair<uint64_t, std::string>> id_and_path;
    for (const auto& entry : std::filesystem::directory_iterator(data_directory, ec)) {
        if (!entry.is_regular_file()) continue;
        std::string name = entry.path().filename().string();
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sst") != 0) continue;
        size_t last_dash = name.rfind('-');
        if (last_dash == std::string::npos) continue;
        std::string bid = name.substr(0, last_dash);
        if (bid != bucket_id) continue;
        std::string hex_id = name.substr(last_dash + 1, name.size() - last_dash - 5);
        uint64_t id = 0;
        try {
            id = std::stoull(hex_id, nullptr, 16);
        } catch (...) {
            continue;
        }
        id_and_path.push_back({id, entry.path().string()});
    }
    std::sort(id_and_path.begin(), id_and_path.end(),
              [](const std::pair<uint64_t, std::string>& a, const std::pair<uint64_t, std::string>& b) {
                  return a.first < b.first;
              });
    for (const auto& p : id_and_path)
        sst_paths.push_back(p.second);
    if (sst_paths.empty()) {
        error = std::make_error_code(std::errc::no_such_file_or_directory);
        return false;
    }
    return true;
}

struct RunCursor {
    std::unique_ptr<SortedRunReader> reader;
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    bool has_current = false;
};

// One input run for a partition merge: the sstable files this partition's
// reader opens (Stage B: a contiguous subset of one run's sstables) plus the
// run's vpmeta. Discovery stays with the caller -- it also owns input-file
// deletion at commit -- so the merge body never rescans the directory.
struct PartitionInputRun {
    std::vector<std::string> sst_paths;
    std::string vpmeta_path;
    // Subset opens mid-run: the first sstable may begin with a straddler tail
    // (a record started in the preceding, not-opened sstable) — the previous
    // partition's responsibility; skip to the first fresh record.
    bool skip_leading_partial = false;
    // First page of the opened subset to actually read. Derived by the caller
    // from the input run's fence pointers so the partition does not read-and-
    // discard its way up to the lower bound. 0 = start at the subset's first
    // page (previous behavior).
    uint64_t start_page = 0;
};

// ── EAGER SUPERSESSION (docs/eager_supersede_design.md, rev 3) ──────────────
// Remove old-generation routes behind the merge's SEAL frontier instead of
// holding two full generations of entry buffers until commit. Ordering law:
// seal (fsync+close) -> publish (metadata union snapshot) -> remove (old
// routes for batches wholly behind the frontier). Default OFF.
static bool EagerSupersedeEnabled() {
    static const bool on = [] {
        const char* e = std::getenv("AXIOM_EAGER_SUPERSEDE");
        return e && e[0] == '1';
    }();
    return on;
}

// Cross-partition state for mid-merge metadata snapshots. Chunk page indices
// live in each partition's ID space until commit rebases them, and partition
// p's final slot base depends on every earlier partition's FINAL sstable
// count -- unknowable mid-merge. So every seal RECOMPUTES the full union with
// the partitions' CURRENT counts as bases: each published snapshot is
// internally consistent at its instant (fences map a page to a POSITION in
// the snapshot's own sstable_ids list), and publish replaces the whole
// object atomically, so positions shifting between snapshots is invisible to
// readers. A snapshot only ever covers SEALED sstables; keys ahead of the
// frontier keep their old routes, so a probe against a snapshot that lacks
// them degrades to the ordinary wasted-probe path, never a wrong result.
struct SealShared {
    std::mutex mu;
    struct PerPart {
        std::vector<ChunkEntry> chunks;              // partition-ID space, sealed only
        std::vector<std::vector<uint8_t>> seps;      // in-stream separators, sealed only
        std::vector<uint64_t> sstable_ids;           // sealed sstables, id order
        std::vector<uint8_t> valid_pages;            // sealed pages' bitmap bytes
        std::vector<uint8_t> first_key, last_key;    // for boundary separators
        bool any = false;
    };
    std::vector<PerPart> parts;                       // indexed by partition ordinal
    std::string output_bucket_id;
    uint16_t output_bucket_number = 0;
};

// Build the union snapshot from every partition's SEALED content. Caller
// holds ss.mu. Replicates the commit-time assembly (rebase to current-count
// slot bases, partition-boundary separators) for the sealed prefix only:
// sealed sstables are always full 16384-page files, so the non-final padding
// rule never applies here. Each snapshot is internally consistent at its
// instant; page->position mappings may shift between snapshots, which is
// invisible because publish replaces the whole object atomically.
static BucketMetadata BuildSealSnapshot(SealShared& ss) {
    BucketMetadata m;
    m.bucket_id = ss.output_bucket_id;
    m.bucket_number = ss.output_bucket_number;
    m.prefix_length = 2;
    uint64_t base_slot = 0;
    const std::vector<uint8_t>* prev_last = nullptr;
    for (auto& part : ss.parts) {
        if (!part.any || part.chunks.empty()) continue;
        const uint64_t delta_pages = (part.sstable_ids.front() - base_slot) * 16384ULL;
        for (const ChunkEntry& c : part.chunks) {
            ChunkEntry rc = c;
            rc.start_page_index -= delta_pages;
            rc.end_page_index -= delta_pages;
            m.chunks.push_back(std::move(rc));
        }
        if (prev_last != nullptr) {
            // Partition-boundary separator: same rule as commit assembly.
            const std::vector<uint8_t>& nk = part.first_key;
            size_t d = 0;
            const size_t ml = std::min(nk.size(), prev_last->size());
            while (d < ml && nk[d] == (*prev_last)[d]) d++;
            m.chunk_separators.emplace_back(
                nk.begin(), nk.begin() + static_cast<ptrdiff_t>(std::min(d + 1, nk.size())));
        }
        for (const auto& s : part.seps) m.chunk_separators.push_back(s);
        m.valid_pages_bitmap.insert(m.valid_pages_bitmap.end(),
                                    part.valid_pages.begin(), part.valid_pages.end());
        base_slot += part.sstable_ids.size();
        m.sstable_ids.insert(m.sstable_ids.end(),
                             part.sstable_ids.begin(), part.sstable_ids.end());
        prev_last = &part.last_key;
    }
    return m;
}

// Everything a partition merge produces besides the sstable/.trl files it
// writes itself: the run-level metadata streams. The caller concatenates
// these across partitions IN PARTITION ORDER and end-writes them at commit
// (docs/partitioned_merges.md); with one partition the concatenation is the
// identity.
struct PartitionOutput {
    // Keys route-flipped inline during the body (arch v2 4b): the merge
    // inserts each 65k hash batch's output routes and removes the same
    // hashes' input routes as it emits, so the end-of-merge sweep is gone.
    uint64_t keys_flipped = 0;
    // ESTIMATOR A (exact, merge-local): output keys the RESIDENT bottom run already carried.
    // The merge already knows this per key -- matched_cursors lists every input holding it --
    // so overlap costs a pointer comparison. n_output = n_res + n_batch - overlap exactly,
    // with no dedup ratio and no FPR correction. Its limitation is timing, not accuracy:
    // it is only known once the merge has run, so it can only inform the NEXT birth.
    uint64_t keys_overlap_resident = 0;
    uint64_t keys_seen_for_overlap = 0;
    // Wait-site attribution for the merge body (seconds). Thread-state
    // sampling showed partition workers ~40% CPU, ~0% disk-wait, ~55%
    // SLEEPING mid-body; these accumulators name the sleep.
    double t_flip = 0;        // flip JOIN waits on the merge thread (critical path)
    double t_flip_worker = 0; // wall time inside PutHashBatch on the flip worker
    double t_acquire = 0;  // AsyncPageWriter::Acquire backpressure
    double t_drain = 0;    // AsyncPageWriter::Drain at rollover/end
    double t_fsync = 0;    // fsync(sstable_fd)
    double t_trlseg = 0;   // WriteSstableTrlSegment (compress+write+fsync .trl)
    double t_refill = 0;   // SortedRunReader::RefillBuffer (incl. prefetch wait)
    std::vector<uint8_t> valid_pages;
    std::vector<ChunkEntry> chunk_objects;   // page indices in the partition's ID space until commit rebases them
    std::vector<std::vector<uint8_t>> chunk_seps;
    std::vector<uint64_t> sstable_ids;
    std::vector<uint8_t> first_key;          // first/last emitted key: commit derives the
    std::vector<uint8_t> last_key;           // partition-boundary chunk separators from these
    // EAGER SUPERSESSION restoration journal: every old-route batch this
    // partition removed (see the seal site). On partitioned-merge failure the
    // caller re-inserts these under all input values BEFORE the unpartitioned
    // retry, closing the no-route window a removal would otherwise leave.
    std::vector<std::vector<uint64_t>> removed_hashes;
};

// Serialize every not-yet-drained chunk entry onto the bmeta byte stream.
// (Was duplicated at the sstable-rotation and end-of-run sites.)
void DrainChunksToBmeta(const std::vector<ChunkEntry>& chunk_objects,
                        size_t& chunks_written,
                        std::vector<uint8_t>& bmeta_buf) {
    while (chunks_written < chunk_objects.size()) {
        const ChunkEntry& chunk = chunk_objects[chunks_written];
        size_t compressed_length_varint_size = VarintSize(chunk.compressed_size);
        size_t total_chunk_entry_size = 2 * sizeof(uint64_t) + sizeof(uint32_t) +
            compressed_length_varint_size + chunk.compressed_size;
        std::vector<uint8_t> chunk_entry(total_chunk_entry_size);
        size_t offset = 0;
        uint64_t start_page_le = chunk.start_page_index;
        std::memcpy(chunk_entry.data() + offset, &start_page_le, sizeof(uint64_t));
        offset += sizeof(uint64_t);
        uint64_t end_page_le = chunk.end_page_index;
        std::memcpy(chunk_entry.data() + offset, &end_page_le, sizeof(uint64_t));
        offset += sizeof(uint64_t);
        uint32_t num_separators_le = chunk.num_separators;
        std::memcpy(chunk_entry.data() + offset, &num_separators_le, sizeof(uint32_t));
        offset += sizeof(uint32_t);
        EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, chunk.compressed_size);
        offset += compressed_length_varint_size;
        std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), chunk.compressed_size);
        bmeta_buf.insert(bmeta_buf.end(), chunk_entry.begin(), chunk_entry.end());
        chunks_written++;
    }
}

// Compress and write one finished sstable's .trl hash segment (fsync'd).
// No-op without a TRLMap. Closes its own fd on every path; never touches
// the sstable fd. (Was duplicated at the rotation and end-of-run sites.)
bool WriteSstableTrlSegment(TRLMap* trl_map,
                            const std::string& data_directory,
                            const std::string& segment_id,
                            int zstd_compression_level,
                            std::error_code& error) {
    if (trl_map == nullptr) return true;
    std::vector<uint8_t> sstable_trlmap_segment = trl_map->TakeSstableSegment(segment_id);
    std::vector<uint8_t> to_write;
    if (!sstable_trlmap_segment.empty()) {
        size_t max_compressed = ZSTD_compressBound(sstable_trlmap_segment.size());
        if (max_compressed == 0) {
            error = std::make_error_code(std::errc::value_too_large);
            return false;
        }
        to_write.resize(max_compressed);
        size_t compressed_size = ZSTD_compress(to_write.data(), max_compressed,
            sstable_trlmap_segment.data(), sstable_trlmap_segment.size(),
            zstd_compression_level);
        if (ZSTD_isError(compressed_size)) {
            error = std::make_error_code(std::errc::invalid_argument);
            return false;
        }
        to_write.resize(compressed_size);
    }
    std::string trl_path = data_directory + "/" + segment_id + ".trl";
    int trl_fd = open(trl_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (trl_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return false;
    }
    if (!to_write.empty()) {
        ssize_t nw = write(trl_fd, to_write.data(), to_write.size());
        if (nw < 0 || static_cast<size_t>(nw) != to_write.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err trl write, errno=" << e_ << std::endl; error = (nw < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(trl_fd);
            return false;
        }
    }
    if (fsync(trl_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(trl_fd);
        return false;
    }
    close(trl_fd);
    return true;
}

// The merge body of a compaction (Stage A2 extraction,
// docs/partitioned_merges.md): K-way-merge the input runs and write the
// output run's sstables plus per-sstable .trl hash segments, with sstable
// ids starting at first_sstable_id (partition p writes ids from its own
// block; chunk page indices derive from the sstable id, so id blocks
// compose without renaming). Everything else -- output-id allocation, the
// metadata end-writes, registration, the route-flip sweep, input deletion --
// stays with the caller. On failure sets error and returns false; partial
// output files may remain (unchanged semantics: a run only exists once
// RegisterCompactedRun lands, orphans are recovery's problem).
bool MergePartition(const std::string& data_directory,
                    const std::string& output_bucket_id,
                    const std::vector<PartitionInputRun>& input_runs,
                    uint64_t first_sstable_id,
                    size_t pages_before_flush,
                    size_t chunk_num_pages,
                    int zstd_compression_level,
                    TRLMap* trl_map,
                    // Input runs' bucket numbers for the INLINE route flip
                    // (empty = flip disabled, e.g. trl_map == nullptr).
                    const std::vector<uint16_t>& flip_input_numbers,
                    PartitionOutput& out,
                    std::error_code& error,
                    // Key range this partition owns: lower-inclusive, upper-exclusive;
                    // empty = unbounded on that side. max_sstables (0 = unlimited)
                    // bounds the partition's id block — exceeding it aborts loudly.
                    const std::vector<uint8_t>& lower_bound = {},
                    const std::vector<uint8_t>& upper_bound = {},
                    uint64_t max_sstables = 0,
                    // IN-PLACE BOTTOM RELABEL: index into input_runs of the resident bottom
                    // run whose level will be RELABELED at commit rather than reset (-1 =
                    // disabled, today's insert-every-key path). Its keys already hold a
                    // route in that level, and the relabel retargets them at the output id
                    // for free -- so staging an insert for them would create a SECOND entry
                    // per key. Only keys the resident did not contribute get flipped.
                    int resident_input_idx = -1,
                    // Level whose retained resident routes are in a mixed-width
                    // transition. The merge already sees each resident key and its
                    // full hash; refresh those routes inline in bounded batches instead
                    // of reconstructing the generation from persistence at commit.
                    int resident_refresh_level = -1,
                    // Index of the resident bottom run among the inputs, for OVERLAP
                    // MEASUREMENT only (-1 = off). Independent of resident_input_idx so the
                    // estimator runs with the relabel path disabled.
                    int overlap_input_idx = -1,
                    // EAGER SUPERSESSION (all three non-null + flag => active): shared
                    // seal-snapshot state, this partition's ordinal in it, and the
                    // publish callback invoked with each union snapshot.
                    SealShared* seal_shared = nullptr,
                    size_t seal_part = 0,
                    const std::function<void(const BucketMetadata&)>* on_seal_publish = nullptr) {
    // Charges this partition's ON-CPU time against its wall time. cmp-rd/cmp-wr
    // io time is already accounted, so wall - cpu - io is the merge's blocked
    // time: the number that says whether the body is computing or waiting.
    CpuScope cpu_span(CpuAccount::kCompactWork);
    const auto t_enter = std::chrono::steady_clock::now();
    // Open one reader per input run (paths discovered by the caller), then
    // advance past records below the partition's lower bound (bounded by one
    // sstable's worth of skipping — the subset choice guarantees it).
    std::vector<RunCursor> cursors;
    cursors.reserve(input_runs.size());
    for (const PartitionInputRun& run : input_runs) {
        auto reader = std::make_unique<SortedRunReader>();
        if (!reader->Open(run.sst_paths, run.vpmeta_path, run.skip_leading_partial,
                          run.start_page)) {
            error = std::make_error_code(std::errc::io_error);
            return false;
        }
        RunCursor cur;
        cur.reader = std::move(reader);
        cur.has_current = cur.reader->Next(cur.key, cur.value);
        if (!lower_bound.empty()) {
            while (cur.has_current && cur.key < lower_bound)
                cur.has_current = cur.reader->Next(cur.key, cur.value);
        }
        cursors.push_back(std::move(cur));
    }
    const auto t_open = std::chrono::steady_clock::now();
    uint64_t keys_emitted = 0;

    uint64_t sstable_id = first_sstable_id;
    std::ostringstream sstable_name;
    sstable_name << data_directory << "/" << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    std::string sstable_file_path = sstable_name.str();

    int sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
    if (sstable_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return false;
    }
    // MERGE WRITE UNIT: 1MB, independent of the flush path's unit. 64KB units
    // left the async writer backpressured (Acquire = 2.8-3.9s of an 11.3s
    // deep-merge loop) and this device measures 331 MB/s at 64KB writes vs
    // 397 at 1MB -- merge output is strictly sequential, so take the large
    // unit. All buffer-relative logic below is generic in the unit; 256
    // divides 16384 and satisfies ValidateFlushParams' constraints.
    pages_before_flush = 256;
    const size_t buffer_size = kPageSize * pages_before_flush;
    // Merge output pages go through AsyncPageWriter for the same reason as the
    // flush path (see async_page_writer.h): this thread alternates heavy CPU
    // (merge loop, prefix compression, TRLMap route-flip) with blocking
    // O_DIRECT writes, so the device sat at ~41-63% of its capability. In churn
    // compaction is the DOMINANT byte consumer -- its read traffic alone is
    // 228 MB/s and it writes 2.5x the bytes per user op that a load does -- so
    // decoupling here matters more in steady state than the flush side did.
    AsyncPageWriter page_writer(buffer_size, 8, IoAccount::kCompactWrite);  // 8x1MB
    if (page_writer.alloc_failed()) {
        close(sstable_fd);
        { std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " page buffer alloc" << std::endl; error = std::error_code(ENOMEM, std::system_category()); }
        return false;
    }
    uint8_t* output_buffer = page_writer.Acquire();  // zeroed by the pool

    std::vector<uint8_t> ovp_acc(pages_before_flush);
    // All metadata streams accumulate in memory and are end-written by the
    // caller at commit (chunk entries stay in chunk_objects — the caller
    // serializes the bmeta bytes from them after any partition rebase).
    // Durability contract unchanged: the run only exists at
    // RegisterCompactedRun, which follows all metadata fsyncs.
    std::vector<uint8_t> output_valid_pages;
    std::vector<uint8_t> separator_acc;
    uint64_t num_seps = 0;
    std::vector<ChunkEntry> chunk_objects;
    std::vector<std::vector<uint8_t>> chunk_seps;
    uint64_t chunk_start_page = first_sstable_id * 16384;
    uint64_t chunk_valid_pages = 0;  // valid pages in the CURRENT (open) chunk
    std::vector<uint64_t> sstable_ids_created;
    sstable_ids_created.push_back(first_sstable_id);

    uint64_t last_byte_pos = 2;
    uint64_t pages_written = 0;
    uint64_t total_pages_written = 0;
    std::vector<uint8_t> last_key;

    // EAGER SUPERSESSION pending-removal queue: each flushed hash batch,
    // tagged with the absolute output page position at flush time. A batch's
    // OLD-generation routes are removed only once every page at or before its
    // tag is sealed AND published (seal -> publish -> remove; see the seal
    // site below and docs/eager_supersede_design.md rev 3). Bounded: entries
    // drain at every seal, so at most ~one sstable's worth of hashes pends.
    struct PendingRemoval {
        std::vector<uint64_t> hashes;
        // Bit i means input cursor i actually contributed this output key.
        // Removal must preserve this provenance: a truncated route matching
        // the hash in some OTHER input value belongs to another key and must
        // not be consumed. One bit therefore means one value-scoped decrement.
        std::vector<uint64_t> input_masks;
        uint64_t page_tag;
    };
    std::vector<PendingRemoval> pending_rm;
    size_t pending_rm_next = 0;   // drained prefix cursor
    const bool eager_supersede =
        EagerSupersedeEnabled() && trl_map != nullptr && !flip_input_numbers.empty() &&
        flip_input_numbers.size() <= 64 && seal_shared != nullptr &&
        on_seal_publish != nullptr && resident_input_idx < 0;
    // Reused provenance buckets for eager removal. Build all source-specific
    // batches in one pass over each pending hash batch; the old implementation
    // rescanned every hash once per merge input (normally 8x).
    std::vector<std::vector<uint64_t>> rm_hashes_by_input(flip_input_numbers.size());
    std::vector<std::vector<uint64_t>> rm_hashes_inflight(flip_input_numbers.size());
    if (eager_supersede) {
        for (auto& hashes : rm_hashes_by_input) hashes.reserve(65536);
        for (auto& hashes : rm_hashes_inflight) hashes.reserve(65536);
    }
    std::thread rm_thread;
    std::atomic<bool> rm_failed{false};
    struct RemovalJoinGuard {
        std::thread& t;
        ~RemovalJoinGuard() { if (t.joinable()) t.join(); }
    } removal_join_guard{rm_thread};
    auto join_removal = [&]() -> bool {
        if (rm_thread.joinable()) rm_thread.join();
        return !rm_failed.load(std::memory_order_acquire);
    };

    std::string current_sstable_segment_id;
    {
        std::ostringstream oss;
        oss << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
        current_sstable_segment_id = oss.str();
    }

    // Segment-append batching: per-key appends took a (sharded) lock plus a
    // string-keyed map lookup for every merged key. Buffer locally, flush in
    // bulk — always BEFORE the segment is Taken at rotation/end.
    std::vector<uint64_t> seg_hash_buf;
    if (trl_map != nullptr) seg_hash_buf.reserve(65536);
    std::vector<uint64_t> seg_rm_mask_buf;
    if (eager_supersede) seg_rm_mask_buf.reserve(65536);
    // Relabel mode only: the subset of this batch's keys that need an actual route insert
    // (i.e. the resident bottom run did NOT already carry them). Kept separate from
    // seg_hash_buf because the .trl segment must still list EVERY output key -- it is the
    // output's on-disk hash list, not a route-flip set.
    std::vector<uint64_t> flip_hash_buf;
    if (trl_map != nullptr && resident_input_idx >= 0) {
        flip_hash_buf.reserve(65536);
    }
    std::vector<uint64_t> resident_refresh_buf;
    if (trl_map != nullptr && resident_input_idx >= 0 && resident_refresh_level >= 0)
        resident_refresh_buf.reserve(65536);
    // WHICH ID THE BODY'S INSERTS CARRY.
    //   normal:  the output id -- routes point at the new run as they are created.
    //   relabel: the RESIDENT's id, i.e. the level that is about to BECOME the output at
    //            commit. Inserting under the output id would be a route-loss bug:
    //            LevelForValue(output) resolves to the SPARE level during the body, and the
    //            commit-time swap hands the spare the retired id -- so every non-resident
    //            key would end up labelled with a deleted run.
    //            Under the resident's id these entries join the very level the relabel
    //            retargets, so resident and non-resident keys flip together in one step.
    //            In the window before that they name a run that does not hold them: a
    //            benign FALSE POSITIVE under the established superset envelope (the key is
    //            still reachable through its graded input, which is not deleted until after
    //            the relabel), never a transient absence.
    // REPLACE MODE REMOVED. Wiping a chunk on first touch deleted routes before their
    // replacements arrived (the merge streams ~8M-hash batches; the first batch to reach a
    // chunk re-added only its own share), which is a direct insert-before-remove violation.
    // MEASURED: miss=108 transient misses and a 3.70x entry LEAK (99.8M entries vs 26.9M
    // on-disk KVs) -- caught by the entries==disk-KV invariant, invisible to the sweeps.
    // Duplicate collapse belongs to the existing remove path (Compact), not to wiping.
    const bool replace_mode = false;
    // In relabel mode newcomers stage in the empty spare under the future
    // output id. That pending value is not readable before registration, so
    // it cannot generate wrong-resident probes. Commit structurally splices
    // the spare into the retained resident level before the O(1) relabel.
    const bool append_new_generation = false;
    const uint16_t flip_output_num = BucketIdToNumber(output_bucket_id);
    // Inline-flip staging: insert-before-remove per 8M-hash batch (see
    // flush_seg_hashes). 64MB cap per partition.
    constexpr size_t kInlineFlipBatch = 8u << 20;
    std::vector<uint64_t> flip_buf;
    // INSERT ONLY, ASYNC. Removing in here was unsound and the ladder caught
    // it (259 unrecovered read misses in one 100M churn): hash-driven removal
    // is lookahead-lossy, so a removed hash can take an ALIASED key's input
    // route -- and with interleaved batches that victim may not have its
    // output route yet. The insert-before-remove invariant is per ALIAS
    // CLASS, not per key: ALL inserts must precede ANY remove. Inserts alone
    // only ADD routes, so they are safe to overlap the body; the remove pass
    // stays offline (CompactRuns), after every insert has landed.
    //
    // ASYNC: wait-site attribution showed the body is ~96% waits on three
    // INDEPENDENT resources serialized on one thread -- input reads (refill),
    // output-write backpressure (acquire), and this flip. Running the flip's
    // PutHashBatch on a worker overlaps it with both IO waits. Bound: ONE
    // batch in flight (join before launching the next), so the transient is
    // <= 2 x 64MB per partition and memory stays the same order as before.
    // A worker failure is recorded and fails the merge at the next join --
    // missing output routes would otherwise become reader misses.
    std::thread flip_thread;
    std::vector<uint64_t> flip_inflight;
    std::atomic<bool> flip_failed{false};
    double flip_worker_s = 0;  // wall time inside PutHashBatch on the worker
    struct FlipJoinGuard {    // error paths must never leak a joinable thread
        std::thread& t;
        ~FlipJoinGuard() { if (t.joinable()) t.join(); }
    } flip_join_guard{flip_thread};
    auto join_flip = [&]() -> bool {
        if (flip_thread.joinable()) {
            const auto tj0 = std::chrono::steady_clock::now();
            flip_thread.join();
            out.t_flip += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - tj0).count();
        }
        return !flip_failed.load(std::memory_order_acquire);
    };
    auto do_flip = [&]() -> bool {
        if (trl_map == nullptr || flip_input_numbers.empty() || flip_buf.empty())
            return true;
        if (!join_flip()) { flip_buf.clear(); return false; }
        flip_inflight = std::move(flip_buf);
        flip_buf.clear();
        out.keys_flipped += flip_inflight.size();
        flip_thread = std::thread([trl_map, &flip_inflight, flip_output_num,
                                   replace_mode, append_new_generation,
                                   &flip_failed, &flip_worker_s]() {
            const auto tw0 = std::chrono::steady_clock::now();
            try {
                if (!flip_inflight.empty()) {
                    trl_map->PutHashBatch(flip_inflight.data(), flip_inflight.size(),
                                          flip_output_num, std::string(), replace_mode,
                                          append_new_generation);
                }
            } catch (const std::exception& e) {
                std::cerr << "[tiering] inline flip FAILED: " << e.what() << std::endl;
                flip_failed.store(true, std::memory_order_release);
            }
            flip_worker_s += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - tw0).count();
        });
        return true;
    };
    auto flush_seg_hashes = [&]() {
        if (trl_map != nullptr && !seg_hash_buf.empty()) {
            trl_map->AppendHashesToSegment(seg_hash_buf.data(), seg_hash_buf.size(),
                                           current_sstable_segment_id);
            // The full key hash is already in hand while merging. Refresh retained
            // bottom routes here, while the input generation is still published and
            // readable. Sorting is bounded to this 65K staging buffer; .trl files stay
            // persistence-only and commit no longer rebuilds an O(bottom-size) vector.
            if (!resident_refresh_buf.empty()) {
                std::sort(resident_refresh_buf.begin(), resident_refresh_buf.end());
                if (!trl_map->RefreshRoutesByHashBatch(
                        resident_refresh_buf.data(), resident_refresh_buf.size(),
                        flip_input_numbers[static_cast<size_t>(resident_input_idx)])) {
                    std::cerr << "[tiering] FATAL: inline resident refresh could not "
                              << "match one route per witnessed key (n="
                              << resident_refresh_buf.size() << ")" << std::endl;
                    std::abort();
                }
                resident_refresh_buf.clear();
            }
            // INLINE ROUTE FLIP (arch v2 4b): stage this batch's output-route
            // INSERTS; do_flip runs them (async) at the 8M-hash consolidation
            // bound, NOT per 65k -- a batch's hashes span the whole level, so
            // every PutHashBatch call pays the dense-rebuild fixed cost in
            // every touched chunk (per-65k flips measured 20M merge body
            // 5.4s -> 31.4s). Output-id candidates resolve through
            // pending_merge_inputs_ until the output publishes; input-route
            // REMOVES stay offline in CompactRuns (alias-class invariant --
            // see do_flip). On a partitioned-merge failure the unpartitioned
            // retry re-emits every key: duplicate (hash, output) routes are
            // bounded inflation that heals when the output is itself merged.
            if (!flip_input_numbers.empty()) {
                // In relabel mode the flip set is the NON-RESIDENT keys only (staged
                // separately at emit); otherwise it is every output key, as before.
                if (resident_input_idx >= 0)
                    flip_buf.insert(flip_buf.end(), flip_hash_buf.begin(), flip_hash_buf.end());
                else
                    flip_buf.insert(flip_buf.end(), seg_hash_buf.begin(), seg_hash_buf.end());
            }
            // EAGER SUPERSESSION: retain every emitted hash plus the exact
            // contributing-input mask, tagged with the current absolute
            // output page. Copied BEFORE the clear below.
            if (eager_supersede) {
                pending_rm.push_back({seg_hash_buf, seg_rm_mask_buf,
                                      sstable_id * 16384 + total_pages_written + pages_written});
            }
            seg_hash_buf.clear();
            seg_rm_mask_buf.clear();
            flip_hash_buf.clear();
            if (flip_buf.size() >= kInlineFlipBatch) do_flip();
        }
    };

    std::vector<uint8_t> kv_buf_res;
    kv_buf_res.reserve(4094);

    // Close the current chunk at end_page (exclusive, global page index).
    // The ONLY way a ChunkEntry is created: called at the 1024th-valid-page
    // boundary and at end-of-run, unconditionally. Zero accumulated separators
    // is a legitimate single-valid-page chunk (its stream compresses to an
    // empty frame). Invariants hold by construction: every chunk emitted
    // exactly once with its final range; inter-chunk separators = chunks - 1.
    auto close_current_chunk = [&](uint64_t end_page) -> bool {
        static const uint8_t kEmpty = 0;
        const void* src = separator_acc.empty() ? static_cast<const void*>(&kEmpty)
                                                : static_cast<const void*>(separator_acc.data());
        size_t max_compressed_size = ZSTD_compressBound(separator_acc.size());
        if (max_compressed_size == 0) return false;
        std::vector<uint8_t> compressed(max_compressed_size);
        // SEPARATOR stream only -- see the note in src/flush.cpp's close_current_chunk.
        size_t compressed_size = axiom::CompressSeparators(
            compressed.data(), max_compressed_size,
            src, separator_acc.size(), zstd_compression_level);
        if (ZSTD_isError(compressed_size)) return false;
        compressed.resize(compressed_size);
        ChunkEntry entry;
        entry.start_page_index = chunk_start_page;
        entry.end_page_index = end_page;
        entry.num_separators = static_cast<uint32_t>(num_seps);
        entry.compressed_size = compressed.size();
        entry.compressed_data = std::move(compressed);
        chunk_objects.push_back(std::move(entry));
        chunk_start_page = end_page;
        separator_acc.clear();
        num_seps = 0;
        return true;
    };

    // K-way merge loop (mirror flush, but with readers and the deferred
    // route-flip's segment append instead of Put). No per-key vector copies:
    // the min is tracked by cursor index and compared by reference, cursors
    // holding the winning key are recorded as INDICES in the same pass (the
    // advancement loop then needs no key comparisons — comparing against a
    // reference there would read keys the loop itself is overwriting), and
    // key/value alias the winner's buffers, valid until that advancement.
    std::vector<size_t> matched_cursors;
    matched_cursors.reserve(cursors.size());
    while (true) {
        int min_idx = -1;
        for (size_t i = 0; i < cursors.size(); ++i) {
            if (!cursors[i].has_current) continue;
            if (min_idx == -1 || cursors[i].key < cursors[static_cast<size_t>(min_idx)].key)
                min_idx = static_cast<int>(i);
        }
        if (min_idx == -1) break;

        const std::vector<uint8_t>& min_key = cursors[static_cast<size_t>(min_idx)].key;
        // Partition stop: everything from the upper bound on belongs to the
        // next partition (upper-exclusive; min_key is the smallest live key,
        // so every remaining record is out of range too).
        if (!upper_bound.empty() && !(min_key < upper_bound)) break;
        // All runs holding this key, in index order; winner = last of them
        // (dedup: second-run-wins / more-recent-wins).
        matched_cursors.clear();
        for (size_t i = 0; i < cursors.size(); ++i) {
            if (!cursors[i].has_current) continue;
            if (static_cast<int>(i) != min_idx && cursors[i].key != min_key) continue;
            matched_cursors.push_back(i);
        }
        const size_t winner_idx = matched_cursors.back();
        const std::vector<uint8_t>& key = cursors[winner_idx].key;
        const std::vector<uint8_t>& value = cursors[winner_idx].value;

        // ESTIMATOR A: exact overlap with the resident bottom run. One pointer comparison
        // per key over a list already built for dedup, so it costs nothing measurable.
        if (overlap_input_idx >= 0) {
            ++out.keys_seen_for_overlap;
            for (size_t ci : matched_cursors) {
                if (static_cast<int>(ci) == overlap_input_idx) {
                    ++out.keys_overlap_resident;
                    break;
                }
            }
        }

        // Deferred route flipping: the merge writes the .trl hash segment only.
        // Routes keep pointing at the (published, readable) INPUT runs for the
        // whole merge, so reads never hold a reference to the unregistered
        // output — the post-registration sweep below flips them. (The old
        // per-key Compact here put the index temporally AHEAD of the data:
        // measured 0.4->2.7 wasted probes/get across one merge as covered keys
        // fell back to recency walks.)
        if (trl_map != nullptr) {
            const uint64_t out_hash = trl_map->HashOfKey(key.data(), key.size());
            seg_hash_buf.push_back(out_hash);
            if (eager_supersede) {
                uint64_t input_mask = 0;
                for (size_t ci : matched_cursors) {
                    if (ci < flip_input_numbers.size() &&
                        flip_input_numbers[ci] != flip_output_num)
                        input_mask |= uint64_t{1} << ci;
                }
                seg_rm_mask_buf.push_back(input_mask);
            }
            if (resident_input_idx >= 0) {
                bool resident_contributed = false;
                for (size_t ci : matched_cursors) {
                    if (static_cast<int>(ci) == resident_input_idx) {
                        resident_contributed = true;
                        break;
                    }
                }
                if (resident_contributed) {
                    // Retained in place. Re-witness its complete hash now; the bounded
                    // segment flush refreshes exactly one matching physical route.
                    if (resident_refresh_level >= 0)
                        resident_refresh_buf.push_back(out_hash);
                    ++out.keys_flipped;
                } else {
                    flip_hash_buf.push_back(out_hash);   // genuinely new bottom route
                }
            }
            if (seg_hash_buf.size() >= 65536) flush_seg_hashes();
        }
        if (out.first_key.empty()) out.first_key = key;
        ++keys_emitted;

        // From here on: same as flush (page construction, kv_buf, separator/chunk, write)
        size_t key_varint_size = VarintSize(key.size());
        size_t value_varint_size = VarintSize(value.size());
        size_t kv_size = key_varint_size + value_varint_size + key.size() + value.size();
        // Serialize into the reused buffer directly (resize past the reserve
        // grows its capacity once for the rare oversized record) — the old
        // fresh-vector-then-copy paid an allocation plus a full kv copy per
        // key. (cur_prefix removed: computed, never read.)
        std::vector<uint8_t>& kv_buf = kv_buf_res;
        kv_buf.resize(kv_size);
        EncodeVarint(kv_buf.data(), key_varint_size, key.size());
        std::memcpy(kv_buf.data() + key_varint_size, key.data(), key.size());
        size_t bytes_after_key = key_varint_size + key.size();
        EncodeVarint(kv_buf.data() + bytes_after_key, value_varint_size, value.size());
        std::memcpy(kv_buf.data() + bytes_after_key + value_varint_size, value.data(), value.size());

        if (ovp_acc[pages_written] == 0) {
            size_t offset = last_byte_pos % kPageSize;
            output_buffer[last_byte_pos - offset] = static_cast<uint8_t>(offset >> 8);
            output_buffer[last_byte_pos - offset + 1] = static_cast<uint8_t>(offset & 0xFF);
            if (!last_key.empty()) {
                size_t diff_depth = 0;
                size_t min_len = std::min(key.size(), last_key.size());
                while (diff_depth < min_len && key[diff_depth] == last_key[diff_depth])
                    diff_depth++;
                std::vector<uint8_t> separator(key.begin(), key.begin() + static_cast<ptrdiff_t>(diff_depth + 1));
                if (std::getenv("AXIOM_CHUNK_TRACE") && chunk_valid_pages >= chunk_num_pages) {
                    fprintf(stderr,
                            "[chunk-trace] event: cvp=%llu cnp=%zu global=%llu sst=%llu total=%zu pw=%zu num_seps=%zu\n",
                            (unsigned long long)chunk_valid_pages, chunk_num_pages,
                            (unsigned long long)(sstable_id * 16384 + total_pages_written + pages_written),
                            (unsigned long long)sstable_id, (size_t)total_pages_written, (size_t)pages_written,
                            (size_t)num_seps);
                }
                if (chunk_valid_pages == chunk_num_pages) {
                    // This page begins a NEW chunk; the boundary separator IS the
                    // inter-chunk separator, by definition.
                    if (!close_current_chunk(sstable_id * 16384 + total_pages_written + pages_written)) {
                        error = std::make_error_code(std::errc::invalid_argument);
                        close(sstable_fd);
                        return false;
                    }
                    chunk_seps.push_back(std::move(separator));
                    chunk_valid_pages = 0;
                } else {
                    size_t separator_varint_size = VarintSize(separator.size());
                    size_t old_size = separator_acc.size();
                    separator_acc.resize(old_size + separator_varint_size + separator.size());
                    EncodeVarint(separator_acc.data() + old_size, separator_varint_size, separator.size());
                    std::memcpy(separator_acc.data() + old_size + separator_varint_size, separator.data(), separator.size());
                    num_seps++;
                }
            }
            chunk_valid_pages++;
        }
        ovp_acc[pages_written] = 1;
        last_key = key;

        size_t bytes_written = 0;
        size_t bytes_to_write = kv_buf.size();
        while (bytes_written < bytes_to_write) {
            size_t rem_in_page = kPageSize - (last_byte_pos % kPageSize);
            size_t to_copy = std::min(rem_in_page, bytes_to_write - bytes_written);
            std::memcpy(output_buffer + last_byte_pos, kv_buf.data() + bytes_written, to_copy);
            bytes_written += to_copy;
            last_byte_pos += to_copy;
            pages_written += (last_byte_pos % kPageSize == 0) ? 1 : 0;

            if (pages_written == pages_before_flush) {
                // Hand off and take a fresh buffer; blocks only when every
                // pooled buffer is still in flight. Errors surface at the next
                // Drain(), which always precedes an fsync or a publish.
                page_writer.Submit(sstable_fd, output_buffer, buffer_size);
                {
                    const auto ta0 = std::chrono::steady_clock::now();
                    output_buffer = page_writer.Acquire();  // already zeroed
                    out.t_acquire += std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - ta0).count();
                }
                for (size_t i = 0; i < pages_before_flush; i += 8) {
                    uint8_t vp = 0;
                    if (ovp_acc[i] != 0) vp |= (1 << 0);
                    if (ovp_acc[i + 1] != 0) vp |= (1 << 1);
                    if (ovp_acc[i + 2] != 0) vp |= (1 << 2);
                    if (ovp_acc[i + 3] != 0) vp |= (1 << 3);
                    if (ovp_acc[i + 4] != 0) vp |= (1 << 4);
                    if (ovp_acc[i + 5] != 0) vp |= (1 << 5);
                    if (ovp_acc[i + 6] != 0) vp |= (1 << 6);
                    if (ovp_acc[i + 7] != 0) vp |= (1 << 7);
                    output_valid_pages.push_back(vp);
                }
                std::memset(ovp_acc.data(), 0, ovp_acc.size());
                last_byte_pos = 0;
                pages_written = 0;
                total_pages_written += pages_before_flush;
            }
            last_byte_pos += 2 * (last_byte_pos % kPageSize == 0 ? 1 : 0);

            if (total_pages_written == 16384) {
                // Every queued page must land before this file is synced+closed.
                const auto td0 = std::chrono::steady_clock::now();
                if (int de = page_writer.Drain(); de != 0) {
                    { std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " async write errno=" << de << std::endl; error = std::error_code(de, std::system_category()); }
                    close(sstable_fd);
                    return false;
                }
                const auto td1 = std::chrono::steady_clock::now();
                out.t_drain += std::chrono::duration<double>(td1 - td0).count();
                if (fsync(sstable_fd) < 0) {
                    { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                    close(sstable_fd);
                    return false;
                }
                const auto td2 = std::chrono::steady_clock::now();
                out.t_fsync += std::chrono::duration<double>(td2 - td1).count();
                flush_seg_hashes();
                const auto td3 = std::chrono::steady_clock::now();
                if (!WriteSstableTrlSegment(trl_map, data_directory, current_sstable_segment_id,
                                            zstd_compression_level, error)) {
                    close(sstable_fd);
                    return false;
                }
                out.t_trlseg += std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - td3).count();
                close(sstable_fd);
                // ── EAGER SUPERSESSION at the seal (seal -> publish -> remove) ──
                // The just-sealed file is durable and closed; sstable_id still
                // names it. Ordering inside this block is the correctness law:
                //  1. FLIP first: a batch's new-generation INSERT rides flip_buf
                //     to the async 8M-bound flip, so a sealed batch may not be
                //     inserted yet — removing its old routes then would leave a
                //     key with NO route. Force the flip and join it.
                //  2. PUBLISH the union snapshot (fences through the frontier),
                //     so the new routes lead to readable data.
                //  3. REMOVE old-generation routes for batches wholly behind
                //     the frontier. Each hash is scoped only to the input
                //     cursor values that actually contributed that key.
                if (eager_supersede) {
                    // The previous seal's removals have had a full SST write
                    // interval to run. Join only before reusing their buffers;
                    // this pipelines route retirement behind merge output.
                    if (!join_removal()) {
                        error = std::make_error_code(std::errc::io_error);
                        return false;
                    }
                    if (!do_flip() || !join_flip()) {
                        error = std::make_error_code(std::errc::io_error);
                        return false;
                    }
                    const uint64_t frontier = (sstable_id + 1) * 16384ULL;
                    BucketMetadata snap;
                    {
                        std::lock_guard<std::mutex> lk(seal_shared->mu);
                        auto& pp = seal_shared->parts[seal_part];
                        size_t n_ch = 0;
                        while (n_ch < chunk_objects.size() &&
                               chunk_objects[n_ch].end_page_index <= frontier)
                            n_ch++;
                        pp.chunks.assign(chunk_objects.begin(),
                                         chunk_objects.begin() + static_cast<ptrdiff_t>(n_ch));
                        const size_t n_sep = n_ch > 0 ? n_ch - 1 : 0;
                        pp.seps.assign(chunk_seps.begin(),
                                       chunk_seps.begin() +
                                           static_cast<ptrdiff_t>(std::min(n_sep, chunk_seps.size())));
                        pp.sstable_ids = sstable_ids_created;  // ends at the sealed id here
                        pp.valid_pages.assign(
                            output_valid_pages.begin(),
                            output_valid_pages.begin() +
                                static_cast<ptrdiff_t>(std::min<size_t>(
                                    output_valid_pages.size(),
                                    sstable_ids_created.size() * (16384 / 8))));
                        pp.first_key = out.first_key;
                        // Current last emitted key >= every sealed key and < the
                        // next partition's first key (partitions are key-disjoint),
                        // so it is a valid boundary-separator input for the prefix.
                        pp.last_key = last_key;
                        pp.any = n_ch > 0;
                        snap = BuildSealSnapshot(*seal_shared);
                    }
                    (*on_seal_publish)(snap);
                    // Drain boundary = PUBLISHED coverage, which ends at the last
                    // CLOSED chunk (chunk_start_page), NOT the file frontier.
                    // close_current_chunk fires only when the next chunk's first
                    // page arrives, so the sealed file's last chunk is still open
                    // here and its pages are fence-unaddressable until the next
                    // seal; draining to the frontier removed those keys' old
                    // routes anyway (gate failures 1+2: miss=359, single
                    // candidate, probe clamped inside span [0,48128) with 49152
                    // pages sealed). The open chunk also always holds the KV torn
                    // across the file boundary (~every seal at 96B records),
                    // whose continuation bytes aren't even written yet — so its
                    // keys MUST keep their old routes. Strict <: a batch tagged T
                    // can hold keys on partial page T itself.
                    uint64_t rm_hashes = 0, rm_tag_lo = UINT64_MAX, rm_tag_hi = 0;
                    const size_t rm_first = pending_rm_next;
                    while (pending_rm_next < pending_rm.size() &&
                           pending_rm[pending_rm_next].page_tag < chunk_start_page) {
                        auto& pr = pending_rm[pending_rm_next];
                        rm_tag_lo = std::min(rm_tag_lo, pr.page_tag);
                        rm_tag_hi = std::max(rm_tag_hi, pr.page_tag);
                        rm_hashes += pr.hashes.size();
                        if (!pr.hashes.empty()) {
                            // Preserve merge provenance. A truncated hash can
                            // alias unrelated keys in several input values;
                            // only a run that actually supplied this key owes
                            // one route instance. Within one value identical
                            // entries are count-interchangeable, including a
                            // deepest single-value level (valueBits == 0).
                            for (size_t hi = 0; hi < pr.hashes.size(); ++hi) {
                                uint64_t mask = hi < pr.input_masks.size()
                                    ? pr.input_masks[hi] : 0;
                                while (mask != 0) {
                                    const unsigned vi = static_cast<unsigned>(__builtin_ctzll(mask));
                                    mask &= mask - 1;
                                    if (vi < rm_hashes_by_input.size())
                                        rm_hashes_by_input[vi].push_back(pr.hashes[hi]);
                                }
                            }
                            // RESTORATION JOURNAL: a partitioned-merge failure
                            // retries unpartitioned after unlinking outputs, and a
                            // removal cannot be un-run -- without this journal,
                            // removed keys would have NO route until the retry
                            // re-seals past them (a read-miss window). The caller
                            // re-inserts these hashes under ALL input values on
                            // failure: the true input's route is restored among
                            // them; the rest are bounded alias inflation that
                            // heals at the next merge. Cost: 8B/key for the
                            // merge's duration (a .trl readback could replace it).
                            out.removed_hashes.push_back(std::move(pr.hashes));
                        }
                        pr.hashes = {};
                        pending_rm_next++;
                    }
                    bool have_removals = false;
                    for (const auto& hashes : rm_hashes_by_input)
                        have_removals = have_removals || !hashes.empty();
                    if (have_removals) {
                        rm_hashes_inflight.swap(rm_hashes_by_input);
                        for (auto& hashes : rm_hashes_by_input) hashes.clear();
                        rm_thread = std::thread(
                            [trl_map, &rm_hashes_inflight, &flip_input_numbers,
                             flip_output_num, &rm_failed]() {
                                try {
                                    for (size_t vi = 0;
                                         vi < flip_input_numbers.size(); ++vi) {
                                        const uint16_t source_value = flip_input_numbers[vi];
                                        if (source_value == flip_output_num) continue;
                                        auto& hashes = rm_hashes_inflight[vi];
                                        if (hashes.empty()) continue;
                                        const std::vector<uint16_t> one_value{source_value};
                                        trl_map->RemoveRoutesByHashBatchIncremental(
                                            hashes.data(), hashes.size(), one_value);
                                    }
                                } catch (...) {
                                    rm_failed.store(true, std::memory_order_release);
                                }
                            });
                    }
                    if (const char* trace = std::getenv("AXIOM_EAGER_TRACE");
                        trace != nullptr && trace[0] == '1') {
                        std::ostringstream rmo;
                        struct timespec ts_rm{};
                        clock_gettime(CLOCK_MONOTONIC, &ts_rm);
                        rmo << "[seal-rm] mono="
                            << (ts_rm.tv_sec + ts_rm.tv_nsec / 1e9)
                            << " out=" << output_bucket_id
                            << " flipnum=" << flip_output_num
                            << " sst=" << sstable_id << " csp=" << chunk_start_page
                            << " frontier=" << frontier
                            << " drained_batches=" << (pending_rm_next - rm_first)
                            << " hashes=" << rm_hashes;
                        if (rm_hashes > 0)
                            rmo << " tags=[" << rm_tag_lo << "," << rm_tag_hi << "]";
                        rmo << " pending=" << (pending_rm.size() - pending_rm_next)
                            << " rmvals=[";
                        for (uint16_t v : flip_input_numbers) rmo << " " << v;
                        rmo << " ]\n";
                        std::cerr << rmo.str();
                    }
                }
                sstable_id++;
                {
                    std::ostringstream oss;
                    oss << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
                    current_sstable_segment_id = oss.str();
                }
                sstable_ids_created.push_back(sstable_id);
                if (max_sstables != 0 && sstable_ids_created.size() > max_sstables) {
                    // Partition overflowed its pre-assigned id block — never
                    // silently spill into a neighbor's ids. Loud abort; the
                    // caller retries unpartitioned.
                    std::cerr << "[tiering] partition id-block OVERFLOW: " << output_bucket_id
                              << " base=" << first_sstable_id << " block=" << max_sstables << std::endl;
                    error = std::make_error_code(std::errc::result_out_of_range);
                    return false;
                }
                std::ostringstream new_sstable_name;
                new_sstable_name << data_directory << "/" << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
                sstable_file_path = new_sstable_name.str();
                sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
                if (sstable_fd < 0) {
                    { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                    return false;
                }
                total_pages_written = 0;
                // NOTE: last_key is NOT cleared — the sorted key stream is continuous
                // across sstable rollovers. Clearing it made the first first-key event
                // of each new sstable skip separator/chunk-close logic entirely: the
                // old num_seps trigger then closed chunks one page late per rollover
                // (the original boundary read misses), and a page-count trigger
                // overshoots its equality and never closes again.
            }
        }

        // Advance all readers that had the winning key (recorded by index up
        // front — key comparisons here would race this loop's own overwrites,
        // including through the min_key reference).
        for (size_t mi = 0; mi < matched_cursors.size(); ++mi) {
            const size_t i = matched_cursors[mi];
            cursors[i].has_current = cursors[i].reader->Next(cursors[i].key, cursors[i].value);
            // NOTE: input ssts are NOT unlinked mid-merge. Progressive
            // unlinking deleted a key's input data before the output was
            // registered -- readable NOWHERE for the merge's remaining
            // duration (measured: merge-length read-visibility holes under
            // churn; fallbacks can't help when the files are gone). All input
            // files are deleted at commit, after the output is registered and
            // published -- the same ordering the markers and metadata follow.
            // Trade: inputs+output coexist on disk during a merge (standard
            // LSM transient space amplification).
        }
    }

    // Close the final chunk unconditionally: a chunk exists from its first valid
    // page, and zero accumulated separators is a legitimate single-page chunk.
    // (The old guarded emit + end_page fixup silently folded a zero-separator
    // final chunk into its predecessor, losing the boundary separator — the
    // fence off-by-one behind the 10M-scale read misses.)
    size_t actual_pages = (last_byte_pos + kPageSize - 1) / kPageSize;
    if (chunk_valid_pages > 0) {
        if (!close_current_chunk(sstable_id * 16384 + total_pages_written + actual_pages)) {
            error = std::make_error_code(std::errc::invalid_argument);
            close(sstable_fd);
            return false;
        }
    }
    if (actual_pages > 0) {
        size_t bytes_to_write_final = actual_pages * kPageSize;  // block-aligned
        page_writer.Submit(sstable_fd, output_buffer, bytes_to_write_final);
        output_buffer = nullptr;  // owned by the writer from here
        const auto tfd0 = std::chrono::steady_clock::now();
        if (int de = page_writer.Drain(); de != 0) {
            { std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " async write errno=" << de << std::endl; error = std::error_code(de, std::system_category()); }
            close(sstable_fd);
            return false;
        }
        out.t_drain += std::chrono::duration<double>(
            std::chrono::steady_clock::now() - tfd0).count();
        size_t pages_to_pack = ((actual_pages + 7) / 8) * 8;
        for (size_t i = 0; i < pages_to_pack; i += 8) {
            uint8_t vp = 0;
            if (i < ovp_acc.size() && ovp_acc[i] != 0) vp |= (1 << 0);
            if (i + 1 < ovp_acc.size() && ovp_acc[i + 1] != 0) vp |= (1 << 1);
            if (i + 2 < ovp_acc.size() && ovp_acc[i + 2] != 0) vp |= (1 << 2);
            if (i + 3 < ovp_acc.size() && ovp_acc[i + 3] != 0) vp |= (1 << 3);
            if (i + 4 < ovp_acc.size() && ovp_acc[i + 4] != 0) vp |= (1 << 4);
            if (i + 5 < ovp_acc.size() && ovp_acc[i + 5] != 0) vp |= (1 << 5);
            if (i + 6 < ovp_acc.size() && ovp_acc[i + 6] != 0) vp |= (1 << 6);
            if (i + 7 < ovp_acc.size() && ovp_acc[i + 7] != 0) vp |= (1 << 7);
            output_valid_pages.push_back(vp);
        }
    }
    // Unconditional drain: the final-write Drain sits inside
    // "if (actual_pages > 0)", so with an empty last buffer mid-loop submits
    // could still be in flight here. Nothing outstanding when we declare durable.
    const auto te0 = std::chrono::steady_clock::now();
    if (int de = page_writer.Drain(); de != 0) {
        { std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " async write errno=" << de << std::endl; error = std::error_code(de, std::system_category()); }
        close(sstable_fd);
        return false;
    }
    const auto te1 = std::chrono::steady_clock::now();
    out.t_drain += std::chrono::duration<double>(te1 - te0).count();
    if (fsync(sstable_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(sstable_fd);
        return false;
    }
    const auto te2 = std::chrono::steady_clock::now();
    out.t_fsync += std::chrono::duration<double>(te2 - te1).count();
    flush_seg_hashes();
    // Residual inline-flip batch, then JOIN: the partition's routes are all
    // in (or the merge fails) before it reports success.
    if (!do_flip() || !join_flip() || !join_removal()) {
        { std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " inline flip failed" << std::endl; error = std::error_code(EIO, std::system_category()); }
        close(sstable_fd);
        return false;
    }
    out.t_flip_worker = flip_worker_s;
    const auto te3 = std::chrono::steady_clock::now();
    if (!WriteSstableTrlSegment(trl_map, data_directory, current_sstable_segment_id,
                                zstd_compression_level, error)) {
        close(sstable_fd);
        return false;
    }
    out.t_trlseg += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - te3).count();
    close(sstable_fd);

    out.valid_pages = std::move(output_valid_pages);
    out.chunk_objects = std::move(chunk_objects);
    out.chunk_seps = std::move(chunk_seps);
    out.sstable_ids = std::move(sstable_ids_created);
    out.last_key = std::move(last_key);
    for (const RunCursor& c : cursors)
        if (c.reader) out.t_refill += c.reader->RefillSeconds();
    {
        const auto t_done = std::chrono::steady_clock::now();
        const double loop_s = std::chrono::duration<double>(t_done - t_open).count();
        const double waits = out.t_flip + out.t_acquire + out.t_drain +
                             out.t_fsync + out.t_trlseg + out.t_refill;
        std::cerr << "[tiering] partition " << output_bucket_id << " base=" << first_sstable_id
                  << ": open=" << std::fixed << std::setprecision(2)
                  << std::chrono::duration<double>(t_open - t_enter).count()
                  << "s loop=" << loop_s
                  << "s keys=" << keys_emitted
                  << " ssts=" << out.sstable_ids.size()
                  << " | waits flip=" << out.t_flip
                  << " (flipw=" << out.t_flip_worker << ")"
                  << " acq=" << out.t_acquire
                  << " drain=" << out.t_drain
                  << " fsync=" << out.t_fsync
                  << " trlseg=" << out.t_trlseg
                  << " refill=" << out.t_refill
                  << " sum=" << waits << " (" << std::setprecision(0)
                  << (loop_s > 0 ? 100.0 * waits / loop_s : 0.0)
                  << "% of loop)" << std::setprecision(2) << std::endl;
    }
    return true;
}

}  // namespace

std::optional<BucketMetadata> CompactRuns(
    const std::string& data_directory,
    const std::vector<std::string>& input_bucket_ids,
    BucketIdAllocator* bucket_id_allocator,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    TRLMap* trl_map,
    std::error_code& error,
    int output_tier,
    uint32_t output_tier_window,
    const std::function<void(const BucketMetadata&)>& on_output_registered,
    int consumed_level_idx,
    int consumed_level_idx2,
    const std::function<void(const std::string&)>& on_output_allocated,
    int merge_partitions,
    const std::function<void(const BucketMetadata&)>& on_seal_publish) {
    const auto t_f0 = std::chrono::steady_clock::now();
    error.clear();
    if (input_bucket_ids.empty()) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    if (!bucket_id_allocator) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    if (!ValidateFlushParams(pages_before_flush, error))
        return std::nullopt;

    // Allocate output bucket ID before touching any source runs.
    std::string output_bucket_id = (output_tier >= 0)
        ? bucket_id_allocator->AllocateBucketInTier(static_cast<uint32_t>(output_tier), error,
                                                   output_tier_window)
        : bucket_id_allocator->AllocateBucket(error);
    if (output_bucket_id.empty())
        return std::nullopt;

    struct ReleaseGuard {
        BucketIdAllocator* alloc = nullptr;
        std::string bucket_id;
        bool committed = false;
        ~ReleaseGuard() {
            if (!committed && alloc && !bucket_id.empty())
                alloc->ReleaseBucket(alloc->ParseBucketId(bucket_id));
        }
    } release_guard;
    release_guard.alloc = bucket_id_allocator;
    release_guard.bucket_id = output_bucket_id;

    if (on_output_allocated)
        on_output_allocated(output_bucket_id);
    std::cerr << "[tiering] alloc-out " << output_bucket_id << std::endl;

    // Seq range for the compacted run (union of input runs).
    uint64_t min_seq = 0, max_seq = 0;
    bool first = true;
    for (const std::string& bid : input_bucket_ids) {
        uint32_t id = bucket_id_allocator->ParseBucketId(bid);
        auto range = bucket_id_allocator->GetRunSeqRange(id);
        if (!range) {
            error = std::make_error_code(std::errc::no_such_file_or_directory);
            return std::nullopt;
        }
        if (first) {
            min_seq = range->first;
            max_seq = range->second;
            first = false;
        } else {
            if (range->first < min_seq) min_seq = range->first;
            if (range->second > max_seq) max_seq = range->second;
        }
    }

    // Discover each input run's files once, up front: the merge body opens
    // its readers from these paths, and the commit tail below deletes exactly
    // these paths (never a re-scan -- the directory has moved on by then).
    std::vector<PartitionInputRun> input_runs;
    input_runs.reserve(input_bucket_ids.size());
    for (const std::string& bucket_id : input_bucket_ids) {
        PartitionInputRun run;
        if (!DiscoverRunPaths(data_directory, bucket_id, run.sst_paths, run.vpmeta_path, error))
            return std::nullopt;
        input_runs.push_back(std::move(run));
    }

    uint16_t output_bucket_uint16 = BucketIdToNumber(output_bucket_id);
    struct OutputValueReadGuard {
        TRLMap* map;
        uint16_t value;
        bool active = false;
        ~OutputValueReadGuard() {
            if (map != nullptr && active) map->SetValueReadSuppressed(value, false);
        }
    } output_value_read_guard{trl_map, output_bucket_uint16};
    if (trl_map != nullptr) {
        // Fresh bucket: replenish its lookahead width before any entries are
        // written under it (regeneration; see docs/trlmap_lookahead_registry.md).
        trl_map->NotifyBucketCreated(output_bucket_uint16);
        trl_map->SetValueReadSuppressed(output_bucket_uint16, true);
        output_value_read_guard.active = true;
    }
    // Input bucket numbers for the inline route flip (see flush_seg_hashes).
    std::vector<uint16_t> flip_inputs;
    if (trl_map != nullptr) {
        flip_inputs.reserve(input_bucket_ids.size());
        for (const std::string& bid : input_bucket_ids)
            flip_inputs.push_back(BucketIdToNumber(bid));
    }
    // ── IN-PLACE BOTTOM RELABEL (opt-in: AXIOM_TRLMAP_RELABEL=1) ────────────────────────
    // The bottom's resident half is consumed ENTIRELY by this merge, its entries carry no
    // value bits (the id is cfg.valueMin), and MEASURED at 100M the destination's geometry
    // equals the source's (bsp27/la5 both ends) with 90.8% of its population already
    // resident. So instead of inserting a route per output key into the spare half and
    // wiping this one, we retarget this level at the output id in O(1) at commit -- inside
    // the window where BOTH the registered output and the not-yet-deleted inputs are
    // readable, so no route ever names absent data.
    //
    // resident_input_idx names that run among the inputs; its keys must NOT be staged for
    // insertion (the relabel already retargets them, a second entry would duplicate).
    static const bool relabel_enabled =
        [] { const char* e = std::getenv("AXIOM_TRLMAP_RELABEL"); return e && e[0] == '1'; }();
    int resident_input_idx = -1;
    int width_transition_level = -1;
    int staging_newcomer_level = -1;
    struct StagingReadGuard {
        TRLMap* map;
        int& level;
        ~StagingReadGuard() {
            if (map != nullptr && level >= 0)
                map->SetLevelReadSuppressed(static_cast<uint32_t>(level), false);
        }
    } staging_read_guard{trl_map, staging_newcomer_level};
    // ─── ESTIMATOR A wiring (measurement only, runs with relabel DISABLED) ──────────────
    // Identify the resident bottom run among the inputs by its bucket id, so the body can
    // count how many output keys it already carried. That count is the EXACT overlap:
    //   n_output = n_res + n_batch - overlap
    // with no dedup ratio and no FPR correction. Compare it against the ratio the sizing
    // actually used to see how wrong that ratio was.
    int overlap_input_idx = -1;
    if (trl_map != nullptr && consumed_level_idx2 >= 0) {
        const auto lls0 = trl_map->GetLevelLayout();
        const size_t bi0 = static_cast<size_t>(consumed_level_idx2);
        if (bi0 < lls0.size()) {
            for (size_t i = 0; i < flip_inputs.size(); ++i) {
                if (flip_inputs[i] == lls0[bi0].cfg.valueMin) {
                    overlap_input_idx = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    if (relabel_enabled && trl_map != nullptr && consumed_level_idx2 >= 0) {
        const auto lls = trl_map->GetLevelLayout();
        const size_t bi = static_cast<size_t>(consumed_level_idx2);
        // Only the single-value bottom shape may be relabeled; anything else falls back to
        // the insert-and-reset path (RelabelLevelValue would refuse anyway).
        if (bi < lls.size() && lls[bi].cfg.valueBits == 0 &&
            lls[bi].cfg.valueMin == lls[bi].cfg.valueMax) {
            // ONLY if the relabel is actually representable. The body is about to skip
            // inserting the resident keys on the strength of it, so a refusal at commit
            // would lose them. Ordering is the usual blocker: level value ranges must
            // ascend with level index, and the bottom's two ids alternate, so roughly
            // every other generation cannot be expressed as a relabel and falls back to
            // the insert-and-reset path.
            // Retain resident routes and insert only genuine newcomers. After all output
            // hashes are durable, one sorted generation sweep rewrites the complete bottom
            // multiset at full width without ever duplicating resident entries; the
            // bottom's chunk/bitmap table remains singular for the entire merge.
            if (trl_map->CanRelabelLevelValue(static_cast<uint32_t>(consumed_level_idx2),
                                              output_bucket_uint16)) {
                for (size_t i = 0; i < flip_inputs.size(); ++i) {
                    if (flip_inputs[i] == lls[bi].cfg.valueMin) {
                        resident_input_idx = static_cast<int>(i);
                        break;
                    }
                }
            } else {
                std::cerr << "[gb-birth] relabel not representable for level "
                          << consumed_level_idx2 << " -> id " << output_bucket_uint16
                          << "; using insert+reset" << std::endl;
            }
            // ── RESHAPE BEFORE REASSIGN ────────────────────────────────────────────────
            // The relabel keeps this level's entries, so it inherits the MERGED population
            // -- resident + everything this merge folds in. Sized for the old generation it
            // is immediately over capacity: measured bsp23/8.39M slots inheriting 10.95M
            // entries (load factor 1.31), runs stop terminating and the sweep makes no
            // progress at all. So grow it FIRST, before the body writes anything, which
            // also puts the body's inserts straight into the final geometry.
            //
            // Done here rather than at commit deliberately: this is the last point where
            // abandoning the relabel is free. If the reshape cannot reach the target (the
            // regeneration-debt gate blocks widening once a value's lookahead width hits
            // 0), we drop back to insert+reset BEFORE the body has skipped a single
            // resident insert, so the fallback is exact rather than lossy.
            if (resident_input_idx >= 0) {
                uint64_t n_proj = trl_map->GetLevelPackedEntryCount(
                    static_cast<size_t>(consumed_level_idx2));
                if (consumed_level_idx >= 0)
                    n_proj += trl_map->GetLevelPackedEntryCount(
                        static_cast<size_t>(consumed_level_idx));
                if (n_proj == 0) n_proj = 1;
                if (!trl_map->EnsureLevelCapacity(
                        static_cast<uint32_t>(consumed_level_idx2), n_proj)) {
                    std::cerr << "[gb-birth] reshape FAILED for level " << consumed_level_idx2
                              << " (n_proj=" << n_proj << "); abandoning relabel, "
                              << "using insert+reset" << std::endl;
                    resident_input_idx = -1;
                } else {
                    // Mixed-width window: old resident entries retain the parked alternate;
                    // genuine newcomers use the restored full width. The alternate is
                    // cleared only after the transition-wide output sweep has rewritten
                    // every physical bottom entry exactly once.
                    const auto prepared = trl_map->GetLevelLayout();
                    const auto& prepared_bottom =
                        prepared[static_cast<size_t>(consumed_level_idx2)];
                    const bool already_full =
                        prepared_bottom.minValueWidth == prepared_bottom.cfg.lookaheadBits;
                    const bool transition_ok = already_full ||
                        (prepared_bottom.minValueWidth != 0 &&
                         trl_map->BeginWidthTransition(
                             static_cast<uint32_t>(consumed_level_idx2)));
                    if (!transition_ok) {
                        std::cerr << "[gb-birth] width transition unavailable for level "
                                  << consumed_level_idx2 << "; abandoning relabel, using "
                                  << "insert+reset" << std::endl;
                        resident_input_idx = -1;
                    } else {
                        width_transition_level = already_full ? -1 : consumed_level_idx2;
                        for (size_t li = 0; li < prepared.size(); ++li) {
                            if (static_cast<int>(li) != consumed_level_idx2 &&
                                prepared[li].cfg.valueMin == output_bucket_uint16 &&
                                prepared[li].cfg.valueMax == output_bucket_uint16) {
                                staging_newcomer_level = static_cast<int>(li);
                                break;
                            }
                        }
                        if (staging_newcomer_level < 0) {
                            std::cerr << "[gb-birth] no spare level names output id "
                                      << output_bucket_uint16 << "; abandoning relabel"
                                      << std::endl;
                            resident_input_idx = -1;
                            width_transition_level = -1;
                        } else {
                            trl_map->SetLevelReadSuppressed(
                                static_cast<uint32_t>(staging_newcomer_level), true);
                        }
                        std::cerr << "[gb-birth] relabel: level " << consumed_level_idx2
                                  << " reshaped for n_proj=" << n_proj << ", keeping "
                                  << trl_map->GetLevelPackedEntryCount(
                                         static_cast<size_t>(consumed_level_idx2))
                                  << " routes in place -> id " << output_bucket_uint16
                                  << std::endl;
                    }
                }
            }
        }
    }
    const auto t_f1 = std::chrono::steady_clock::now();  // alloc+seq+discover+notify

    // ---- Stage B partition planning (docs/partitioned_merges.md) ----
    // Splitters come from the largest input's per-sstable first keys
    // (header-exact: see SstableFirstKey). P_eff collapses to 1 whenever
    // there are no usable splitters (small merges) or any sstable first key
    // is unreadable — never guess a subset boundary.
    int P_eff = 1;
    std::vector<std::vector<uint8_t>> splitters;
    std::vector<std::vector<std::vector<uint8_t>>> input_first_keys;  // [input][sstable]; index 0 unused (-inf)
    if (merge_partitions > 1 && input_runs.size() > 0) {
        bool plan_ok = true;
        input_first_keys.resize(input_runs.size());
        size_t largest = 0;
        for (size_t i = 0; i < input_runs.size(); ++i) {
            const auto& paths = input_runs[i].sst_paths;
            input_first_keys[i].resize(paths.size());
            for (size_t s = 1; s < paths.size() && plan_ok; ++s) {
                input_first_keys[i][s] = SstableFirstKey(paths[s]);
                if (input_first_keys[i][s].empty()) plan_ok = false;
            }
            if (paths.size() > input_runs[largest].sst_paths.size()) largest = i;
        }
        const size_t m = input_runs[largest].sst_paths.size();
        if (plan_ok && m >= 2) {
            const auto& cands = input_first_keys[largest];  // ascending (key order == sstable order)
            std::vector<std::vector<uint8_t>> picks;
            for (int j = 1; j < merge_partitions; ++j) {
                size_t idx = (static_cast<size_t>(j) * m) / static_cast<size_t>(merge_partitions);
                if (idx < 1) idx = 1;
                if (idx > m - 1) idx = m - 1;
                picks.push_back(cands[idx]);
            }
            for (auto& k : picks) {
                if (splitters.empty() || splitters.back() < k)
                    splitters.push_back(std::move(k));  // strictly increasing: a key equal to a
                                                        // splitter lands in exactly one partition
            }
            P_eff = static_cast<int>(splitters.size()) + 1;
        }
    }

    // Id blocks: partition p writes sstable ids from p*id_block. Output
    // sstables per partition can't exceed its input sstables (dedup only
    // shrinks; page packing is identical), so the total input count plus
    // slack bounds every partition. Overflow is a loud abort in the body.
    uint64_t id_block = 4;
    for (const auto& r : input_runs) id_block += r.sst_paths.size();

    auto unlink_output_sstable = [&](uint64_t sid) {
        std::ostringstream oss;
        oss << data_directory << "/" << output_bucket_id << "-" << std::hex
            << std::setfill('0') << std::setw(4) << sid << ".sst";
        UnlinkSstAndTrl(oss.str());
    };

    // EAGER SUPERSESSION shared state: one snapshot slot per partition, output
    // identity for the metadata the seal sites publish. Inert unless the flag,
    // the callback, and an active flip are all present.
    SealShared seal_shared;
    const bool seal_active = EagerSupersedeEnabled() && on_seal_publish != nullptr &&
                             trl_map != nullptr && !flip_inputs.empty();
    if (seal_active) {
        seal_shared.output_bucket_id = output_bucket_id;
        seal_shared.output_bucket_number = output_bucket_uint16;
        seal_shared.parts.resize(static_cast<size_t>(std::max(1, P_eff)));
    }

    std::vector<PartitionOutput> parts;
    if (P_eff == 1) {
        // Unpartitioned: one body call over the full range, id block base 0
        // — byte-identical to the pre-extraction merge.
        parts.resize(1);
        if (!MergePartition(data_directory, output_bucket_id, input_runs,
                            /*first_sstable_id=*/0, pages_before_flush,
                            chunk_num_pages, zstd_compression_level, trl_map,
                            flip_inputs, parts[0], error,
                            /*lower_bound=*/{}, /*upper_bound=*/{}, /*max_sstables=*/0,
                            resident_input_idx, width_transition_level, overlap_input_idx,
                            seal_active ? &seal_shared : nullptr, 0,
                            seal_active ? &on_seal_publish : nullptr))
            return std::nullopt;
    } else {
        // Per-partition contiguous sstable subsets per input: records with
        // keys in [lo, hi) can only START in sstables [s_lo, s_hi]; one extra
        // sstable is included for a final record whose tail straddles out of
        // s_hi (its key still belongs to this partition).
        const std::vector<uint8_t> kNoBound;
        // Fence pointers for each input run, loaded once per merge (not per
        // partition). Used only to pick a start page; a load failure degrades to
        // the previous scan-from-the-subset-start behavior, never to a wrong
        // result.
        std::vector<BucketMetadata> input_meta(input_bucket_ids.size());
        std::vector<char> input_meta_ok(input_bucket_ids.size(), 0);
        for (size_t i = 0; i < input_bucket_ids.size(); ++i) {
            std::error_code lec = input_meta[i].load_from_disk(data_directory, input_bucket_ids[i]);
            input_meta_ok[i] = lec ? 0 : 1;
        }
        auto subset_for = [&](size_t i, const std::vector<uint8_t>& lo,
                              const std::vector<uint8_t>& hi) {
            const auto& paths = input_runs[i].sst_paths;
            const auto& fks = input_first_keys[i];
            const size_t m = paths.size();
            size_t s_lo = 0, s_hi = 0;
            for (size_t s = 1; s < m; ++s) {
                if (!lo.empty() && !(lo < fks[s])) s_lo = s;   // fks[s] <= lo
                if (hi.empty() || fks[s] < hi) s_hi = s;
            }
            const size_t s_end = std::min(s_hi + 1, m - 1);
            PartitionInputRun run;
            run.vpmeta_path = input_runs[i].vpmeta_path;
            run.skip_leading_partial = (s_lo > 0);
            run.sst_paths.assign(paths.begin() + static_cast<ptrdiff_t>(s_lo),
                                 paths.begin() + static_cast<ptrdiff_t>(s_end + 1));
            // Skip straight to the page holding the lower bound instead of
            // reading every page before it off the device to discard it.
            // find_candidate_page returns the RIGHTMOST page whose fence key is
            // <= lo, so it lands at or before the first needed record; page
            // indices are run-global, the reader's are subset-relative, hence the
            // s_lo rebase. SIZE_MAX means lo precedes every page => start at 0.
            static const bool seek_disabled =
                std::getenv("AXIOM_NO_MERGE_SEEK") != nullptr;
            if (!lo.empty() && input_meta_ok[i] && !seek_disabled) {
                const size_t cand = input_meta[i].find_candidate_page(lo);
                if (cand != SIZE_MAX) {
                    const uint64_t base =
                        static_cast<uint64_t>(s_lo) * BucketMetadata::PAGES_PER_SSTABLE;
                    if (static_cast<uint64_t>(cand) > base)
                        run.start_page = static_cast<uint64_t>(cand) - base;
                }
            }
            return run;
        };

        parts.resize(static_cast<size_t>(P_eff));
        std::vector<std::error_code> perrs(static_cast<size_t>(P_eff));
        std::vector<char> pok(static_cast<size_t>(P_eff), 0);
        {
            std::vector<std::thread> workers;
            workers.reserve(static_cast<size_t>(P_eff));
            for (int p = 0; p < P_eff; ++p) {
                workers.emplace_back([&, p]() {
                    // Named for per-class scheduler attribution. These anonymous
                    // partition workers are where merge CPU actually lives -- the named
                    // axiom-cmpct threads are only drivers and measure cpu 0.00 -- which
                    // made 1.09-1.30 cores show up as unattributed "axiom-cpp" and look
                    // like hidden waste. It is legitimate compaction work; label it so
                    // the CPU ledger closes. See project_axiom_reader_runqueue: reader
                    // runqueue wait tracks total CPU volume, so attribution matters.
                    pthread_setname_np(pthread_self(), "axiom-part");
                    const std::vector<uint8_t>& lo =
                        (p == 0) ? kNoBound : splitters[static_cast<size_t>(p - 1)];
                    const std::vector<uint8_t>& hi =
                        (p == P_eff - 1) ? kNoBound : splitters[static_cast<size_t>(p)];
                    std::vector<PartitionInputRun> my_inputs;
                    my_inputs.reserve(input_runs.size());
                    for (size_t i = 0; i < input_runs.size(); ++i)
                        my_inputs.push_back(subset_for(i, lo, hi));
                    pok[static_cast<size_t>(p)] =
                        MergePartition(data_directory, output_bucket_id, my_inputs,
                                       static_cast<uint64_t>(p) * id_block,
                                       pages_before_flush, chunk_num_pages,
                                       zstd_compression_level, trl_map,
                                       flip_inputs,
                                       parts[static_cast<size_t>(p)],
                                       perrs[static_cast<size_t>(p)],
                                       lo, hi, id_block, resident_input_idx,
                                       width_transition_level, overlap_input_idx,
                                       seal_active ? &seal_shared : nullptr,
                                       static_cast<size_t>(p),
                                       seal_active ? &on_seal_publish : nullptr) ? 1 : 0;
                });
            }
            for (auto& t : workers) t.join();
        }
        bool all_ok = true;
        for (int p = 0; p < P_eff; ++p) {
            if (!pok[static_cast<size_t>(p)]) all_ok = false;
        }
        if (!all_ok) {
            // Clean every partition's output files and pending .trl segment
            // memory, then retry unpartitioned with the SAME bucket id —
            // stale block-id files would pollute this bucket's discovery.
            std::cerr << "[tiering] partitioned merge FAILED (" << output_bucket_id
                      << ", P=" << P_eff << "); retrying unpartitioned" << std::endl;
            // EAGER SUPERSESSION failure recovery, BEFORE any file is unlinked:
            // removals cannot be un-run, so re-insert every journaled batch
            // under ALL input values — the true input's route is restored among
            // them, the rest are bounded alias inflation healed at the next
            // merge. Until the re-inserts land, reads are still served by the
            // published snapshot over the (not yet unlinked) sealed files.
            if (seal_active) {
                uint64_t restored = 0;
                for (auto& part : parts)
                    for (auto& batch : part.removed_hashes)
                        if (!batch.empty()) {
                            for (uint16_t v : flip_inputs)
                                trl_map->PutHashBatch(batch.data(), batch.size(), v,
                                                      std::string(), false);
                            restored += batch.size();
                        }
                if (restored != 0)
                    std::cerr << "[tiering] eager-supersede RESTORED " << restored
                              << " removed routes under " << flip_inputs.size()
                              << " input values before retry" << std::endl;
                seal_shared.parts.clear();
                seal_shared.parts.resize(1);   // fresh snapshot state for the retry
            }
            for (uint64_t sid = 0; sid < static_cast<uint64_t>(P_eff) * id_block; ++sid) {
                unlink_output_sstable(sid);
                if (trl_map != nullptr) {
                    std::ostringstream oss;
                    oss << output_bucket_id << "-" << std::hex << std::setfill('0')
                        << std::setw(4) << sid;
                    trl_map->TakeSstableSegment(oss.str());  // discard pending hashes
                }
            }
            parts.clear();
            parts.resize(1);
            if (!MergePartition(data_directory, output_bucket_id, input_runs,
                                /*first_sstable_id=*/0, pages_before_flush,
                                chunk_num_pages, zstd_compression_level, trl_map,
                                flip_inputs, parts[0], error,
                                /*lower_bound=*/{}, /*upper_bound=*/{}, /*max_sstables=*/0,
                                resident_input_idx, width_transition_level, overlap_input_idx,
                                seal_active ? &seal_shared : nullptr, 0,
                                seal_active ? &on_seal_publish : nullptr))
                return std::nullopt;
        }
    }

    const auto t_f2 = std::chrono::steady_clock::now();  // plan+merge body

    // ---- commit assembly: concatenate partition outputs in partition order
    // (= id order = key order). Chunk page indices rebase from each
    // partition's id block to its SLOT base (the read path maps page/16384
    // to a POSITION in sstable_ids; the id value only names the file, so id
    // gaps are legal on disk). Every non-final partition's bitmap pads to
    // full 16384-page slots — its last sstable is partial mid-run.
    std::vector<uint8_t> output_valid_pages;
    std::vector<uint64_t> all_sstable_ids;
    std::vector<ChunkEntry> all_chunks;
    std::vector<std::vector<uint8_t>> all_chunk_seps;
    {
        std::vector<size_t> live;
        for (size_t p = 0; p < parts.size(); ++p) {
            if (parts[p].chunk_objects.empty()) {
                // Empty partition (skewed splitters): drop its empty files.
                for (uint64_t sid : parts[p].sstable_ids) unlink_output_sstable(sid);
                continue;
            }
            live.push_back(p);
        }
        if (live.empty()) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        uint64_t base_slot = 0;
        const std::vector<uint8_t>* prev_last = nullptr;
        for (size_t li = 0; li < live.size(); ++li) {
            PartitionOutput& part = parts[live[li]];
            const uint64_t delta_pages = (part.sstable_ids.front() - base_slot) * 16384ULL;
            for (ChunkEntry& c : part.chunk_objects) {
                c.start_page_index -= delta_pages;
                c.end_page_index -= delta_pages;
                all_chunks.push_back(std::move(c));
            }
            if (prev_last != nullptr) {
                // Partition-boundary chunk separator: same rule as the writer's
                // in-stream separators (common prefix plus one differentiating
                // byte of the NEXT key).
                const std::vector<uint8_t>& nk = part.first_key;
                size_t diff_depth = 0;
                const size_t min_len = std::min(nk.size(), prev_last->size());
                while (diff_depth < min_len && nk[diff_depth] == (*prev_last)[diff_depth])
                    diff_depth++;
                all_chunk_seps.emplace_back(
                    nk.begin(),
                    nk.begin() + static_cast<ptrdiff_t>(std::min(diff_depth + 1, nk.size())));
            }
            for (auto& s : part.chunk_seps) all_chunk_seps.push_back(std::move(s));
            if (li + 1 < live.size()) {
                part.valid_pages.resize(part.sstable_ids.size() * (16384 / 8), 0);
            }
            output_valid_pages.insert(output_valid_pages.end(),
                                      part.valid_pages.begin(), part.valid_pages.end());
            base_slot += part.sstable_ids.size();
            all_sstable_ids.insert(all_sstable_ids.end(),
                                   part.sstable_ids.begin(), part.sstable_ids.end());
            prev_last = &part.last_key;
        }
    }
    std::vector<uint8_t> bmeta_buf;
    {
        size_t drained = 0;
        DrainChunksToBmeta(all_chunks, drained, bmeta_buf);
    }

    // Commit end-writes: bmeta, then vpmeta, then csmeta, each opened only
    // now (the merge body never touches these fds -- a shared O_APPEND fd
    // would interleave partitions). Durability contract unchanged: the run
    // only exists at RegisterCompactedRun, which follows all three fsyncs.
    const std::string bmeta_file_path = data_directory + "/" + output_bucket_id + ".bmeta";
    const std::string vpmeta_file_path = data_directory + "/" + output_bucket_id + ".vpmeta";
    const std::string csmeta_file_path = data_directory + "/" + output_bucket_id + ".csmeta";

    int bmeta_fd = open(bmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (bmeta_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return std::nullopt;
    }
    if (!bmeta_buf.empty()) {
        ssize_t bn = write(bmeta_fd, bmeta_buf.data(), bmeta_buf.size());
        if (bn < 0 || static_cast<size_t>(bn) != bmeta_buf.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err bmeta write, errno=" << e_ << std::endl; error = (bn < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(bmeta_fd);
            return std::nullopt;
        }
    }
    if (fsync(bmeta_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(bmeta_fd);
        return std::nullopt;
    }
    close(bmeta_fd);

    int vpmeta_fd = open(vpmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (vpmeta_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return std::nullopt;
    }
    if (!output_valid_pages.empty()) {
        ssize_t n = write(vpmeta_fd, output_valid_pages.data(), output_valid_pages.size());
        if (n < 0 || static_cast<size_t>(n) != output_valid_pages.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err write, errno=" << e_ << std::endl; error = (n < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(vpmeta_fd);
            return std::nullopt;
        }
    }
    if (fsync(vpmeta_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(vpmeta_fd);
        return std::nullopt;
    }
    close(vpmeta_fd);

    int csmeta_fd = open(csmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (csmeta_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return std::nullopt;
    }
    if (!all_chunk_seps.empty()) {
        size_t total_size = 0;
        for (const auto& sep : all_chunk_seps)
            total_size += VarintSize(sep.size()) + sep.size();
        std::vector<uint8_t> csmeta_buffer(total_size);
        size_t offset = 0;
        for (const auto& sep : all_chunk_seps) {
            size_t varint_size = VarintSize(sep.size());
            EncodeVarint(csmeta_buffer.data() + offset, varint_size, sep.size());
            offset += varint_size;
            std::memcpy(csmeta_buffer.data() + offset, sep.data(), sep.size());
            offset += sep.size();
        }
        ssize_t n = write(csmeta_fd, csmeta_buffer.data(), csmeta_buffer.size());
        if (n < 0 || static_cast<size_t>(n) != csmeta_buffer.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err write, errno=" << e_ << std::endl; error = (n < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(csmeta_fd);
            return std::nullopt;
        }
    }
    if (fsync(csmeta_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(csmeta_fd);
        return std::nullopt;
    }
    close(csmeta_fd);
    const auto t_f3 = std::chrono::steady_clock::now();  // assembly+end-writes

    // Retained bottom routes were re-witnessed directly from full keys in the merge body.
    // There is deliberately no .trl reload here: those files are persistence artifacts,
    // not a runtime reconstruction source, and commit must not allocate or sort an
    // O(bottom-generation) hash vector.

    BucketMetadata metadata;
    metadata.bucket_id = output_bucket_id;
    metadata.bucket_number = output_bucket_uint16;
    metadata.prefix_length = 2;
    metadata.valid_pages_bitmap = std::move(output_valid_pages);
    metadata.sstable_ids = std::move(all_sstable_ids);
    metadata.chunks = std::move(all_chunks);
    metadata.chunk_separators = std::move(all_chunk_seps);

    // Only on success, commit in this order:
    //   1. Register the compacted run and let the caller publish its metadata — a concurrent
    //      reader always sees at least one copy of every key (output-then-inputs may briefly
    //      overlap; both hold the same data and recency picks the output).
    //   2. Delete the input runs' FILES.
    //   3. Free the input IDs (RemoveRun) LAST. Run files are named by bucket ID alone, so an
    //      ID must never re-enter the free pool while files bearing its name still exist: a
    //      concurrent flush could reuse the ID and write fresh files that step 2 would then
    //      clobber (observed as whole flush runs vanishing).
    uint32_t output_id = bucket_id_allocator->ParseBucketId(output_bucket_id);
    if (!bucket_id_allocator->RegisterCompactedRun(output_id, min_seq, max_seq, error))
        return std::nullopt;
    release_guard.committed = true;
    if (on_output_registered)
        on_output_registered(metadata);
    // Ordinary output routes become readable exactly with their metadata.
    // Relabel mode keeps the value hidden in its spare until the staged runs
    // are structurally spliced and the resident level changes identity.
    if (trl_map != nullptr && resident_input_idx < 0) {
        trl_map->SetValueReadSuppressed(output_bucket_uint16, false);
        output_value_read_guard.active = false;
    }
    const auto t_f4 = std::chrono::steady_clock::now();  // register+publish

    // Route-flip sweep: NOW that the output is registered and readable, move
    // every merged key's route from the inputs to the output — then (and only
    // then) delete the input files. Ordering gives Rocks-grade atomicity for
    // readers: at every instant, every route points at readable on-disk data
    // (before/during the sweep: inputs; per-key mid-flip: superset of both,
    // insert-before-remove; after: output). Streamed one output sstable's
    // segment at a time (bounded memory); removes run against the FULL input
    // list — sound because the merge consumed the inputs entirely (see
    // TRLMap::CompactHash).
    if (trl_map != nullptr) {
        // Routes were flipped INLINE during the body (MergePartition's
        // flush_seg_hashes, per 65k batch, insert-before-remove) -- the
        // offline sweep below is retired. Log in the established format so
        // downstream tooling keeps parsing; insert time is 0 by construction
        // (it rode the body's IO wait).
        uint64_t flipped = 0;
        uint64_t ov = 0, ovseen = 0;
        for (const PartitionOutput& p : parts) {
            flipped += p.keys_flipped;
            ov += p.keys_overlap_resident;
            ovseen += p.keys_seen_for_overlap;
        }
        if (ovseen > 0) {
            // ESTIMATOR A result: exact overlap this merge saw. n_out/(n_res+n_batch) is the
            // ratio the NEXT birth should have used.
            std::cerr << "[gb-overlap] exact: out=" << ovseen << " from_resident=" << ov
                      << " overlap_frac=" << (double)ov / (double)ovseen << std::endl;
        }
        std::ostringstream in_list;
        for (const std::string& bid : input_bucket_ids)
            in_list << " " << BucketIdToNumber(bid);
        std::cerr << "[tiering] route-flip sweep: " << output_bucket_id << " keys="
                  << flipped << " remove-values=[" << in_list.str()
                  << " ] inputs=" << input_bucket_ids.size()
                  << " insert=0.00s total=0.00s (inline)" << std::endl;
    }
    if (trl_map != nullptr && consumed_level_idx >= 0) {
        // ARCH V2 4e: LEVEL PING-PONG RESET. The merge consumed its source
        // tier's ENTIRE generation half (the scheduler flipped the accepting
        // half before selecting inputs, atomically with allocation), so every
        // route in that level slot is dead BY CONSTRUCTION. Empty the slot
        // wholesale -- O(chunks) frees under chunk locks, no per-entry decode,
        // no hash matching (the alias-class hazard has no operation left to
        // constrain), no .trl read -- then detach its storage. Delta entries
        // naming the retired values are purged first, or a later fold would
        // resurrect a route to unlinked files.
        const auto reset_t0 = std::chrono::steady_clock::now();
        std::vector<uint16_t> input_numbers;
        input_numbers.reserve(input_bucket_ids.size());
        for (const std::string& bid : input_bucket_ids)
            input_numbers.push_back(BucketIdToNumber(bid));
        // ── FLIP IDENTITY FIRST, THEN DESTROY THE INPUT ROUTES ────────────────────────
        // ORDER IS LOAD-BEARING. Keys the resident did not carry were inserted by the body
        // under the RESIDENT's id -- a run that does not hold them -- which is safe only
        // while their graded-input route still exists as a superset. Resetting the graded
        // level before the relabel destroys that route and leaves those keys with a single
        // route naming the wrong run until the relabel lands. MEASURED: exactly that gap
        // produced miss=7 in the churn windows (transient, not permanent -- FORENSIC 0
        // missing and the at-rest sweep read back all 20M -- but a real reader-visible
        // miss, and it failed the run).
        //
        // Relabeling first means every key is covered at every instant: resident keys flip
        // to the output id, non-resident keys still hold their graded route until the very
        // next statement retires it, and by then their bottom route is already correct.
        // EVERY output key has now been re-witnessed by the body, so no entry is left at
        // the old width. Clearing the alternate returns the compare to a single test and
        // ends the transient false-positive cost.
        if (width_transition_level >= 0)
            trl_map->EndWidthTransition(static_cast<uint32_t>(width_transition_level));
        bool relabeled = false;
        if (consumed_level_idx2 >= 0 && resident_input_idx >= 0) {
            if (staging_newcomer_level < 0 ||
                !trl_map->SpliceLevelIntoLevel(
                    static_cast<uint32_t>(staging_newcomer_level),
                    static_cast<uint32_t>(consumed_level_idx2))) {
                std::cerr << "[tiering] FATAL: staged newcomer splice failed "
                          << staging_newcomer_level << " -> " << consumed_level_idx2
                          << std::endl;
                std::abort();
            }
            trl_map->SetLevelReadSuppressed(
                static_cast<uint32_t>(staging_newcomer_level), false);
            relabeled = trl_map->RelabelLevelValue(
                static_cast<uint32_t>(consumed_level_idx2), output_bucket_uint16);
            if (!relabeled) {
                // The body skipped inserting the resident keys on the strength of this
                // succeeding, so a fallback reset would drop them outright.
                std::cerr << "[tiering] FATAL: relabel refused for level "
                          << consumed_level_idx2 << " -> id " << output_bucket_uint16
                          << "; resident routes would be lost" << std::endl;
                std::abort();
            }
        }
        trl_map->PurgeDeltaValues(input_numbers);
        trl_map->ResetLevelSlot(static_cast<uint32_t>(consumed_level_idx));
        trl_map->ReleaseLevelSegments(static_cast<uint32_t>(consumed_level_idx));
        if (consumed_level_idx2 >= 0) {   // 4f: the bottom's consumed resident slot
            // The relabel (if any) already happened above, before the input routes were
            // retired. Anything not relabeled still needs the wholesale reset.
            if (!relabeled) {
                trl_map->ResetLevelSlot(static_cast<uint32_t>(consumed_level_idx2));
                trl_map->ReleaseLevelSegments(static_cast<uint32_t>(consumed_level_idx2));
            }
        }
        const double reset_s = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - reset_t0).count();
        std::ostringstream in_list;
        for (uint16_t nn : input_numbers) in_list << " " << nn;
        std::cerr << "[tiering] route-reset: " << output_bucket_id
                  << " level-slot=" << consumed_level_idx
                  << (consumed_level_idx2 >= 0
                          ? "+" + std::to_string(consumed_level_idx2)
                          : std::string())
                  << " remove-values=[" << in_list.str() << " ] inputs="
                  << input_bucket_ids.size() << " reset="
                  << std::fixed << std::setprecision(2) << reset_s << "s"
                  << std::endl;
    }

    for (size_t j = 0; j < input_bucket_ids.size(); ++j) {
        const std::string& bucket_id = input_bucket_ids[j];
        // ALL input ssts are deleted here (none are unlinked mid-merge).
        for (size_t s = 0; s < input_runs[j].sst_paths.size(); ++s)
            UnlinkSstAndTrl(input_runs[j].sst_paths[s]);
        std::error_code ec;
        std::filesystem::remove(data_directory + "/" + bucket_id + ".vpmeta", ec);
        std::filesystem::remove(data_directory + "/" + bucket_id + ".bmeta", ec);
        std::filesystem::remove(data_directory + "/" + bucket_id + ".csmeta", ec);
    }

    {
        std::ostringstream fr;
        for (const std::string& bid : input_bucket_ids) fr << " " << bid;
        std::cerr << "[tiering] free-inputs" << fr.str() << " (out=" << output_bucket_id << ")" << std::endl;
    }
    for (const std::string& bid : input_bucket_ids) {
        uint32_t id = bucket_id_allocator->ParseBucketId(bid);
        std::error_code rec_ec;
        if (!bucket_id_allocator->RemoveRun(id, rec_ec)) {
            error = rec_ec;
            return std::nullopt;
        }
    }

    {
        const auto t_f5 = std::chrono::steady_clock::now();
        auto sec = [](std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
            return std::chrono::duration<double>(b - a).count();
        };
        std::cerr << "[tiering] merge " << output_bucket_id << " phases:"
                  << std::fixed << std::setprecision(2)
                  << " prep=" << sec(t_f0, t_f1)
                  << " body=" << sec(t_f1, t_f2)
                  << " endw=" << sec(t_f2, t_f3)
                  << " reg=" << sec(t_f3, t_f4)
                  << " sweep+del=" << sec(t_f4, t_f5)
                  << " total=" << sec(t_f0, t_f5)
                  << " P=" << P_eff << std::endl;
    }
    return metadata;
}

// First key of an sstable file — the partition-splitter and subset-selection
// source for partitioned merges (docs/partitioned_merges.md). The KV stream
// is continuous across a run's sstables (a record may straddle a rotation),
// so byte 2 of page 0 is NOT always a record start. Page 0's 2-byte header
// holds the in-page offset of the first record START (0 = the whole page is
// the tail of a straddler) — parse the first FRESH record from there.
// Reads two pages so a key spanning page 0's payload still parses. Returns
// empty on any error — callers fall back to fewer/no splitters or an
// unpartitioned merge, never to a wrong boundary.
std::vector<uint8_t> SstableFirstKey(const std::string& sst_path) {
    std::vector<uint8_t> key;
    const int fd = open(sst_path.c_str(), O_RDONLY);
    if (fd < 0) return key;
    uint8_t raw[2 * kPageSize];
    const ssize_t n = read(fd, raw, sizeof(raw));
    close(fd);
    if (n < static_cast<ssize_t>(kPageSize)) return key;
    const size_t h = (static_cast<size_t>(raw[0]) << 8) | raw[1];
    if (h < 2 || h >= kPageSize) return key;  // continuation-only or corrupt page
    // Logical stream from the first fresh record (page 1's header stripped).
    std::vector<uint8_t> logical;
    logical.reserve(2 * (kPageSize - 2));
    logical.insert(logical.end(), raw + h, raw + kPageSize);
    if (n >= static_cast<ssize_t>(2 * kPageSize)) {
        logical.insert(logical.end(), raw + kPageSize + 2, raw + 2 * kPageSize);
    }
    const auto decoded = DecodeVarint(logical.data(), logical.size());
    const uint32_t klen = decoded.first;
    const size_t vbytes = decoded.second;
    if (vbytes == 0 || klen == 0 || vbytes + klen > logical.size()) return key;
    key.assign(logical.begin() + static_cast<long>(vbytes),
               logical.begin() + static_cast<long>(vbytes + klen));
    return key;
}

// Load a run's key hashes from its .trl segment files: sorted, deduplicated.
// Only full-width (64-bit) records participate; unreadable or malformed files
// contribute nothing. Consumer: the harness's entries==disk-KVs invariant.
std::vector<uint64_t> LoadRunTrlHashes(const std::string& data_directory,
                                       const std::string& bucket_id,
                                       const std::vector<uint64_t>& sstable_ids,
                                       uint32_t* out_min_bits) {
    constexpr size_t kMaxTrlFileSize = 64 * 1024 * 1024;
    std::vector<uint64_t> hashes;
    uint32_t min_bits = 64;
    for (uint64_t sid : sstable_ids) {
        std::ostringstream oss;
        oss << data_directory << "/" << bucket_id << "-" << std::hex << std::setfill('0')
            << std::setw(4) << sid << ".trl";
        const std::string path = oss.str();
        std::error_code ec;
        auto file_sz = std::filesystem::file_size(path, ec);
        if (ec || file_sz == 0 || file_sz > kMaxTrlFileSize) continue;
        std::ifstream f(path, std::ios::binary);
        if (!f) continue;
        std::vector<uint8_t> compressed(static_cast<size_t>(file_sz));
        f.read(reinterpret_cast<char*>(compressed.data()), static_cast<std::streamsize>(file_sz));
        if (!f) continue;
        unsigned long long orig_size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
        if (orig_size == ZSTD_CONTENTSIZE_ERROR || orig_size == ZSTD_CONTENTSIZE_UNKNOWN) continue;
        if (orig_size > kMaxTrlFileSize) continue;
        std::vector<uint8_t> buf(static_cast<size_t>(orig_size));
        size_t dec = ZSTD_decompress(buf.data(), buf.size(), compressed.data(), compressed.size());
        if (ZSTD_isError(dec) || dec != orig_size) continue;
        size_t off = 0;
        while (off + 1 <= buf.size()) {
            const uint32_t num_bits = static_cast<uint32_t>(buf[off]);
            if (num_bits == 0 || num_bits > 64) break;
            const size_t payload_bytes = (num_bits + 7) / 8;
            if (off + 1 + payload_bytes > buf.size()) break;
            uint64_t h = 0;
            for (size_t i = 0; i < payload_bytes; ++i) {
                h |= static_cast<uint64_t>(buf[off + 1 + i]) << (i * 8);
            }
            // Stored value is the TOP num_bits of the hash, right-aligned. Put it
            // back where routing expects it; the low bits stay zero and are never
            // read (slot and lookahead both live above bit 64-K).
            if (num_bits < 64) h <<= (64u - num_bits);
            hashes.push_back(h);
            if (num_bits < min_bits) min_bits = num_bits;
            off += 1 + payload_bytes;
        }
    }
    std::sort(hashes.begin(), hashes.end());
    // NO dedup. At the old 64-bit width std::unique was a provable no-op (the
    // sweep's hash count equalled the sum of its partitions' key counts exactly,
    // in every pre-truncation log), because two distinct keys never share a full
    // hash. At a truncated width it stops being a no-op and starts collapsing
    // DISTINCT keys that happen to share the stored prefix -- and multiplicity is
    // load-bearing: the flush inserts one route per key using full hashes, so a
    // collapsed pair would have two routes inserted and only one removed by the
    // sweep, leaking a stale route on every collision, permanently and
    // cumulatively. Keeping duplicates makes insert and remove counts match the
    // flush's exactly; a duplicate removal that finds nothing is explicitly
    // tolerated (see RemoveRoutesByHashBatch).
    if (out_min_bits) *out_min_bits = min_bits;
    return hashes;
}

}  // namespace axiom
