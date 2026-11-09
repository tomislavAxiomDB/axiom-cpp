// Database::Scan -- ordered range read across memtables and published runs.
//
// See docs/range_scan_plan_2026-09-03.md. Every published run gets a cursor
// positioned by the in-memory fences; every memtable shard contributes cursors
// over its reader-built ordered view (Memtable::OrderIndex) plus a linear
// filter of its unindexed tail; a heap merges them newest-first per key.
//
// I/O shape. A cursor owns two page slabs. The FIRST WAVE reads every run's
// starting page group in one io_uring submission, so the scan pays one device
// round trip before it can merge, not one per run. A REFILL for the run the
// merge is waiting on also prefetches, into the standby slab, any other run
// that is sitting on the last page of its buffer, so the second wave is
// usually the last. Page-group size per run is derived from the run's share
// of resident pages and an adaptive records-per-page estimate; it only sizes
// a read and never decides correctness, and it never exceeds
// kMaxPagesPerRead.
//
// It reuses Get's snapshot protocol exactly: register on memtable sets and
// lease runs under the same locks Get takes, release every lock before I/O,
// and let the existing retirement barriers keep files and memtables alive.
// The write path is untouched; the only memtable change behind this file is
// one release store per Put (Memtable::published_records_).

#include "database.h"
#include "merge_accumulator.h"
#include "merge_operator_registry.h"
#include "version_group_seek.h"
#include "scan_merge_heap.h"
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"
#include "uring_read.h"
#include "read_stage_timing.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <queue>
#include <thread>
#include <vector>

#include <stdlib.h>

#include "absl/container/inlined_vector.h"

namespace axiom {
namespace {

constexpr size_t kPageBytes = 4096;
constexpr size_t kMaxPagesPerRead = 4;
constexpr size_t kSlabBytes = kMaxPagesPerRead * kPageBytes;
constexpr uint64_t kMemtableRecencyBit = uint64_t{1} << 63;
// Fixed per-thread scan workspace: two aligned slabs per run cursor, grown on
// demand and never freed. Bounded by the largest live run count this thread
// has scanned (a per-cursor bound), never by item count.
struct ScanWorkspace {
    std::vector<uint8_t*> slabs;
    std::vector<std::vector<Memtable::OrderEntry>> tails;
    // Adaptive records-per-page estimate (EMA over decoded entry pages).
    double records_per_page = 32.0;
    ~ScanWorkspace() {
        for (uint8_t* p : slabs) ::free(p);
    }
    uint8_t* Slab(size_t i) {
        while (slabs.size() <= i) {
            void* p = nullptr;
            if (::posix_memalign(&p, kPageBytes, kSlabBytes) != 0) return nullptr;
            slabs.push_back(static_cast<uint8_t*>(p));
        }
        return slabs[i];
    }
    // Tail vectors are reused across scans but must not RETAIN the one-time
    // burst of a still-unindexed shard: the first scans after a load see up to
    // a whole shard unindexed and materialise ~47K entries per shard, and a
    // retained 12-byte-entry capacity per shard per thread measured 714 MB of
    // glibc arena RSS at 100M (245 MB when entries were 4 bytes). Anything
    // beyond a small steady-state capacity is released after the scan.
    static constexpr size_t kTailRetainEntries = 4096;
    std::vector<Memtable::OrderEntry>& Tail(size_t i) {
        if (tails.size() <= i) tails.resize(i + 1);
        tails[i].clear();
        return tails[i];
    }
    void ReleaseOversizedTails() {
        for (auto& t : tails) {
            if (t.capacity() > kTailRetainEntries) {
                std::vector<Memtable::OrderEntry>().swap(t);
            }
        }
    }
    void ObservePage(uint32_t records) {
        if (records == 0) return;
        records_per_page = 0.875 * records_per_page + 0.125 * records;
    }
};

// Workspaces are leased per scan, per point batch or per open iterator
// session, and never shared by two live users: a merge resolved inside an
// outer scan, or an iterator kept open across another read on the same thread,
// gets its own slabs. Each thread keeps the workspaces it released, so it holds
// no more than its peak number of simultaneously open readers (a per-cursor
// bound, never an item-count one).
class WorkspaceLease {
public:
    WorkspaceLease() {
        auto& pool = Pool();
        if (pool.empty()) {
            workspace_ = std::make_unique<ScanWorkspace>();
        } else {
            workspace_ = std::move(pool.back());
            pool.pop_back();
        }
    }
    ~WorkspaceLease() {
        workspace_->ReleaseOversizedTails();
        try { Pool().push_back(std::move(workspace_)); }
        catch (const std::bad_alloc&) {}  // still owned here, so it is freed
    }
    WorkspaceLease(const WorkspaceLease&) = delete;
    WorkspaceLease& operator=(const WorkspaceLease&) = delete;
    ScanWorkspace& operator*() const { return *workspace_; }
private:
    static std::vector<std::unique_ptr<ScanWorkspace>>& Pool() {
        static thread_local std::vector<std::unique_ptr<ScanWorkspace>> pool;
        return pool;
    }
    std::unique_ptr<ScanWorkspace> workspace_;
};

// Per-thread reusable scratch for point-read batches. Leased, never shared: a
// read nested on the same thread takes its own instance. Capacity is bounded
// by the batch window (a per-cursor bound, never an item count). Before, every
// window allocated its route vectors (the first route of each key inside a TRL
// chunk lock), its cursor array and its planning vectors from the shared
// glibc arenas: 2.4% of all cycles plus their arena futex traffic at 1B.
template <class T>
class ThreadScratch {
public:
    ThreadScratch() {
        auto& pool = Pool();
        if (pool.empty()) value_ = std::make_unique<T>();
        else { value_ = std::move(pool.back()); pool.pop_back(); }
    }
    ~ThreadScratch() {
        try { Pool().push_back(std::move(value_)); }
        catch (const std::bad_alloc&) {}  // still owned here, so it is freed
    }
    ThreadScratch(const ThreadScratch&) = delete;
    ThreadScratch& operator=(const ThreadScratch&) = delete;
    T* operator->() const { return value_.get(); }
private:
    static std::vector<std::unique_ptr<T>>& Pool() {
        static thread_local std::vector<std::unique_ptr<T>> pool;
        return pool;
    }
    std::unique_ptr<T> value_;
};

// One published run.
struct RunCursor {
    std::shared_ptr<const BucketMetadata> metadata;
    uint16_t bucket = 0;
    uint64_t recency = 0;
    uint64_t sequence = 0;
    RecordType type = RecordType::kPut;
    double share = 0.0;          // fraction of resident pages held by this run
    // An exact durable output covers this source through this inclusive key.
    // The span belongs to an output metadata image leased in the same runs
    // snapshot, not to the mutable redirect map. No per-key state is added.
    MemSpan deferred_through{};
    bool deferred = false;
    bool initial_read_done = false;
    // Covered source keys are obsolete even when the output has NO record
    // (a collected tombstone). Retain every interval, not just the interval
    // containing the initial seek. The usual exact publication shares the
    // destination's existing ranges without copying keys or allocating.
    std::shared_ptr<const BucketMetadata> covered_by;
    std::unique_ptr<BucketMetadataRanges> coverage_intersection;
    size_t coverage_position = 0;
    const BucketMetadataRanges& Coverage() const {
        return coverage_intersection ? *coverage_intersection : covered_by->published_key_ranges;
    }
    const BucketMetadataRange* CoveredRange(MemSpan candidate, bool reverse) {
        if (!covered_by) return nullptr;
        const auto& ranges = Coverage();
        while (coverage_position < ranges.size()) {
            const auto& range = ranges[reverse ? ranges.size() - 1 - coverage_position : coverage_position];
            const Slice candidate_key(candidate.data, candidate.len);
            const int first = candidate_key.compare({range.first.data(), range.first.size()});
            const int last = candidate_key.compare({range.second.data(), range.second.size()});
            if (reverse ? first < 0 : last > 0) { ++coverage_position; continue; }
            return first >= 0 && last <= 0 ? &range : nullptr;
        }
        return nullptr;
    }
    // Borrowed from the immutable metadata lease. Sequential page advances
    // inside one chunk need no additional binary search.
    const ChunkEntry* entry_chunk = nullptr;

    // Two slabs: active (holds the page being decoded) and standby (prefetch).
    uint8_t* slab[2] = {nullptr, nullptr};
    size_t slab_first[2] = {0, 0};
    size_t slab_pages[2] = {0, 0};
    int active = 0;
    uint8_t* page = nullptr;     // current decode page, inside the active slab
    size_t cur_page = SIZE_MAX;  // index of `page`
    size_t next_page = 0;        // next page index to decode
    MemSpan seek_key{};          // borrowed start bound for the initial rewind
    bool range_seek = false;    // forward >= end, reverse < begin after a range jump
    bool range_seek_exclusive = false;
    bool rewind_group = true;
    size_t fence_limit = 0;      // exclusive: pages where a record may begin
    size_t readable_limit = 0;   // exclusive: pages a record may continue into
    size_t page_end = kPageBytes;
    size_t offset = kPageBytes;  // parse offset; >= kPageBytes loads a page
    uint32_t page_records = 0;   // records decoded on the current entry page
    bool exhausted = false;
    bool failed = false;
    bool corrupt = false;
    bool entry_page_published = false;
    const char* failure = nullptr;
    MemSpan key{};
    MemSpan value{};
    uint64_t pages_read = 0;
    uint64_t pages_decoded = 0;   // entry and continuation pages the decoder consumed
    size_t record_page = SIZE_MAX;
    uint16_t record_offset = 0;
    // Reverse traversal stores offsets for one entry page, never a run index.
    std::vector<uint16_t> reverse_offsets;
    size_t reverse_offsets_page = SIZE_MAX;
    size_t reverse_page = SIZE_MAX;
    size_t reverse_before = kPageBytes;
    std::vector<uint8_t> reverse_key;

    // A field lives either in the page buffer or in scratch. Spans are
    // resolved only once the record is complete, because a straddling value
    // refills the page after the key was read (non-aligned runs) and scratch
    // may reallocate while the value is gathered.
    struct FieldRef {
        const uint8_t* page_ptr = nullptr;
        size_t scratch_off = 0;
        uint32_t len = 0;
        bool in_scratch = false;
        bool present = false;
    };
    FieldRef key_ref;
    FieldRef value_ref;
    std::vector<uint8_t> scratch;

    void Fail(const char* why) {
        failed = true;
        exhausted = true;
        failure = why;
    }
    void Corrupt(const char* why) {
        corrupt = true;
        Fail(why);
    }
    bool SlabHas(int s, size_t p) const {
        return slab_pages[s] != 0 && p >= slab_first[s] &&
               p < slab_first[s] + slab_pages[s];
    }
    // Points `page` at index p if it is buffered in either slab.
    bool Select(size_t p) {
        int s = -1;
        if (SlabHas(active, p)) s = active;
        else if (SlabHas(active ^ 1, p)) s = active ^ 1;
        if (s < 0) return false;
        if (s != active) {
            PreserveInPageFields();
            active = s;
        }
        page = slab[active] + (p - slab_first[active]) * kPageBytes;
        cur_page = p;
        return true;
    }
    // True when the next page to decode is not buffered (a refill will be
    // needed before this cursor can advance), and the cursor is live.
    bool AtBufferEnd() const {
        return !exhausted && next_page < readable_limit &&
               !SlabHas(active, next_page) && !SlabHas(active ^ 1, next_page);
    }
    // The page is about to change: any field still referenced in place must
    // be copied out first.
    void PreserveInPageFields() {
        for (FieldRef* f : {&key_ref, &value_ref}) {
            if (!f->present || f->in_scratch || f->page_ptr == nullptr) continue;
            f->scratch_off = scratch.size();
            scratch.insert(scratch.end(), f->page_ptr, f->page_ptr + f->len);
            f->in_scratch = true;
            f->page_ptr = nullptr;
        }
    }
    MemSpan Resolve(const FieldRef& f) const {
        return MemSpan{f.in_scratch ? scratch.data() + f.scratch_off : f.page_ptr,
                       f.len};
    }
};

// Reader: bool(RunCursor& c, size_t first_page) -- must leave page `first_page`
// buffered in one of c's slabs (issuing a wave), or return false on failure.
template <class Reader>
bool EnsurePage(RunCursor& c, Reader& read, size_t p) {
    if (c.Select(p)) return true;
    if (!read(c, p)) return false;
    return c.Select(p);
}

// Sealed bytes can include an open fence chunk that is deliberately absent
// from this immutable publication. Its bitmap still marks record starts, so
// bitmap validity alone does not authorize a scan to walk that unpublished
// tail. Continuation reads have a separate, wider readable extent below.
bool SeekEntryPage(RunCursor& c) {
    const BucketMetadata& md = *c.metadata;
    for (;;) {
        if (c.next_page >= c.fence_limit) {
            c.exhausted = true;
            return false;
        }
        if (!md.chunks.empty() &&
            (c.entry_chunk == nullptr ||
             c.next_page < c.entry_chunk->start_page_index ||
             c.next_page >= c.entry_chunk->end_page_index))
            c.entry_chunk = md.chunk_for_page(c.next_page);
        // Preserve legacy, unchunked metadata's bitmap-based entry extent.
        if (md.chunks.empty() || c.entry_chunk != nullptr) {
            if (md.is_page_valid(c.next_page)) return true;
            ++c.next_page;
            continue;
        }
        // Jump over unpublished/gap pages even when their bitmap bits are set.
        auto it = std::upper_bound(
            md.chunks.begin(), md.chunks.end(), c.next_page,
            [](size_t page, const ChunkEntry& chunk) {
                return page < chunk.start_page_index;
            });
        if (it == md.chunks.end()) {
            c.exhausted = true;
            return false;
        }
        c.next_page = static_cast<size_t>(it->start_page_index);
        c.entry_chunk = &*it;
    }
}

template <class Reader>
bool LoadEntryPage(RunCursor& c, Reader& read, ScanWorkspace& ws) {
    if (!SeekEntryPage(c)) return false;
    ws.ObservePage(c.page_records);
    c.page_records = 0;
    const bool loaded = c.rewind_group ? RewindVersionGroup(*c.metadata,
        c.seek_key.data, c.seek_key.len, c.next_page,
        [&](size_t page, bool) -> const uint8_t* {
            return EnsurePage(c, read, page) ? c.page : nullptr;
        }) : EnsurePage(c, read, c.next_page);
    if (!loaded) {
        // A failed physical read marks the cursor in the reader callback.
        // Otherwise the checked version-group header/extent was malformed.
        if (!c.failed) c.Corrupt("entry-page-record");
        return false;
    }
    c.rewind_group = false;
    c.entry_chunk = c.metadata->chunk_for_page(c.next_page);
    ++c.pages_decoded;
    ++c.next_page;
    const uint16_t start = RecordPageOffset(c.page, c.metadata->record_format);
    if (start < 2 || start >= c.page_end) {
        c.Corrupt("entry-page-header");
        return false;
    }
    c.offset = start;
    c.entry_page_published = true;
    return true;
}

template <class Reader>
bool LoadContinuationPage(RunCursor& c, Reader& read) {
    if (c.next_page >= c.readable_limit) {
        c.Corrupt("continuation-eof");
        return false;
    }
    c.PreserveInPageFields();
    if (!EnsurePage(c, read, c.next_page)) {
        if (!c.failed) c.Fail("continuation-read");
        return false;
    }
    ++c.pages_decoded;
    ++c.next_page;
    c.offset = 2;
    // Finishing an already-published record is allowed beyond its entry chunk.
    // That does not grant permission to start the NEXT record on that page.
    const BucketMetadata& md = *c.metadata;
    c.entry_page_published = c.cur_page < c.fence_limit &&
        (md.chunks.empty() || md.chunk_for_page(c.cur_page) != nullptr);
    return true;
}

// Same MSB-first varint the writer emits and Get decodes.
template <class Reader, class Integer>
bool ReadVarint(RunCursor& c, Reader& read, Integer& out) {
    Integer v = 0;
    for (size_t i = 0; i < (sizeof(Integer) * 8 + 6) / 7; ++i) {
        if (c.offset >= c.page_end && !LoadContinuationPage(c, read)) return false;
        const uint8_t b = c.page[c.offset++];
        if (v > (std::numeric_limits<Integer>::max() >> 7)) break;
        v = (v << 7) | (b & 127);
        if ((b & 128) == 0) { out = v; return true; }
    }
    c.Corrupt("varint-overflow");
    return false;
}

// Bytes of a key or value. In place when the field sits inside the current
// page (always true under align_small_records); otherwise gathered into the
// cursor's scratch across continuation pages.
template <class Reader>
bool ReadBytes(RunCursor& c, Reader& read, uint32_t n, RunCursor::FieldRef& f) {
    f.len = n;
    if (c.offset + n <= c.page_end) {
        f.page_ptr = c.page + c.offset;
        f.in_scratch = false;
        f.present = true;
        c.offset += n;
        return true;
    }
    // Gathering will change pages: move any in-place field out FIRST so its
    // bytes are not appended in the middle of this field's scratch region.
    c.PreserveInPageFields();
    f.in_scratch = true;
    f.page_ptr = nullptr;
    f.scratch_off = c.scratch.size();
    f.present = true;
    uint32_t done = 0;
    while (done < n) {
        if (c.offset >= c.page_end && !LoadContinuationPage(c, read)) return false;
        const uint32_t take = static_cast<uint32_t>(
            std::min<size_t>(n - done, c.page_end - c.offset));
        c.scratch.insert(c.scratch.end(), c.page + c.offset,
                         c.page + c.offset + take);
        c.offset += take;
        done += take;
    }
    return true;
}

// Advances to the next record. false when exhausted or failed.
template <class Reader>
bool SkipValue(RunCursor& c, Reader& read, uint32_t n) {
    if (n <= c.page_end - c.offset) { c.offset += n; return true; }
    c.PreserveInPageFields();
    const size_t remaining = n - (c.page_end - c.offset);
    const size_t last = c.next_page + RecordPageIndex(remaining - 1, c.metadata->page_format);
    if (last >= c.readable_limit) { c.Corrupt("skip-value-eof"); return false; }
    if (!EnsurePage(c, read, last)) { c.Fail("skip-value-read"); return false; }
    ++c.pages_decoded;
    c.next_page = last + 1;
    c.offset = 3 + RecordPagePosition(remaining - 1, c.metadata->page_format);
    c.entry_page_published = last < c.fence_limit &&
        (c.metadata->chunks.empty() || c.metadata->chunk_for_page(last) != nullptr);
    return true;
}

template <class Reader>
bool AdvanceRun(RunCursor& c, Reader& read, ScanWorkspace& ws, bool value = true,
                const Slice* point_key = nullptr, uint64_t read_before = UINT64_MAX) {
    for (;;) {
        if (c.exhausted) return false;
        if (c.offset >= c.page_end && !LoadEntryPage(c, read, ws)) return false;
        c.record_page = c.cur_page;
        c.record_offset = static_cast<uint16_t>(c.offset);
        c.scratch.clear();
        c.key_ref = RunCursor::FieldRef{};
        c.value_ref = RunCursor::FieldRef{};
        uint64_t internal_key_len = 0;
        if (!ReadVarint(c, read, internal_key_len)) return false;
        if (internal_key_len == 0) {
            // Padding sentinel: no further record begins on this page.
            c.offset = c.page_end;
            continue;
        }
        const uint64_t key_len = internal_key_len -
            (c.metadata->record_format == kTypedRecordFormat ? 1 : 0);
        if (key_len > UINT32_MAX) { c.Corrupt("key-overflow"); return false; }
        if (!ReadBytes(c, read, static_cast<uint32_t>(key_len), c.key_ref)) return false;
        c.sequence = c.recency;
        c.type = RecordType::kPut;
        if (c.metadata->record_format == kTypedRecordFormat) {
            uint64_t tag;
            if (!ReadVarint(c, read, tag)) return false;
            if (!DecodeRecordTag(tag, c.metadata->record_base_seq, c.sequence, c.type)) {
                c.Corrupt("record-tag"); return false;
            }
        }
        uint32_t value_len = 0;
        if (!ReadVarint(c, read, value_len)) return false;
        if (IsDeletion(c.type) && value_len != 0) { c.Corrupt("deletion-value"); return false; }
        bool read_value = value;
        if (point_key) {
            const auto k = c.Resolve(c.key_ref);
            const int cmp = Slice(k.data, k.len).compare(*point_key);
            if (cmp > 0 || (cmp != 0 && (c.cur_page != c.record_page ||
                                       value_len >= c.page_end - c.offset))) {
                c.exhausted = true;
                return false;
            }
            read_value = cmp == 0 && c.sequence < read_before;
        }
        if (read_value ? !ReadBytes(c, read, value_len, c.value_ref) : !SkipValue(c, read, value_len))
            return false;
        c.key = c.Resolve(c.key_ref);
        c.value = c.Resolve(c.value_ref);
        ++c.page_records;
        if (!c.entry_page_published) c.offset = c.page_end;
        return true;
    }
}

template <class Reader>
bool PositionRun(RunCursor& c, Reader& read, size_t page, size_t offset) {
    c.key_ref = {};
    c.value_ref = {};
    c.scratch.clear();
    if (!EnsurePage(c, read, page)) { c.Fail("reverse-page-read"); return false; }
    c.next_page = page + 1;
    c.offset = offset;
    c.rewind_group = false;
    c.exhausted = false;
    c.entry_chunk = c.metadata->chunk_for_page(page);
    c.entry_page_published = page < c.fence_limit &&
        (c.metadata->chunks.empty() || c.entry_chunk != nullptr);
    return true;
}

// Decode record starts forward once per page, then choose groups backward.
// A historical group is read forward in descending sequence order to choose
// its first visible version. Payloads of other versions are skipped by extent.
template <class Reader>
bool AdvanceReverseRun(RunCursor& c, Reader& read, ScanWorkspace& ws,
                       uint64_t read_before) {
    const auto& md = *c.metadata;
    while (c.reverse_page != SIZE_MAX && !c.failed) {
        const size_t page = c.reverse_page;
        if (c.reverse_offsets_page != page) {
            c.reverse_offsets.clear();
            if (!PositionRun(c, read, page, 2)) return false;
            // Reverse entry pages bypass LoadEntryPage. Count the page whose
            // record starts we decode here, just as the forward path does.
            ++c.pages_decoded;
            const auto offset = RecordPageOffset(c.page, md.record_format);
            if (offset < 2 || offset >= c.page_end) { c.Corrupt("reverse-page-header"); return false; }
            c.offset = offset;
            while (c.cur_page == page && c.offset < c.page_end && c.page[c.offset] != 0) {
                if (!AdvanceRun(c, read, ws, false)) return false;
                if (c.record_page != page) break;
                c.reverse_offsets.push_back(c.record_offset);
            }
            c.reverse_offsets_page = page;
        }
        const auto it = std::lower_bound(c.reverse_offsets.begin(), c.reverse_offsets.end(),
                                         c.reverse_before);
        if (it == c.reverse_offsets.begin()) {
            c.reverse_page = md.previous_valid_page(page);
            c.reverse_before = c.page_end;
            continue;
        }
        if (!PositionRun(c, read, page, *(it - 1)) || !AdvanceRun(c, read, ws, false)) return false;
        c.reverse_key.assign(c.key.data, c.key.data + c.key.len);
        size_t first_page = page;
        if (md.has_multi_versions && !RewindVersionGroup(md, c.reverse_key.data(),
            c.reverse_key.size(), first_page, [&](size_t p, bool) -> const uint8_t* {
                return EnsurePage(c, read, p) ? c.page : nullptr;
            })) {
            if (!c.failed) c.Corrupt("reverse-version-rewind");
            return false;
        }
        // Ordinary runs have exactly one record per key, so the offset we
        // just selected is already the group boundary.
        size_t first_offset = *(it - 1);
        if (md.has_multi_versions) {
            if (!PositionRun(c, read, first_page, 2)) return false;
            first_offset = RecordPageOffset(c.page, md.record_format);
        }
        if (!PositionRun(c, read, first_page, first_offset)) return false;
        bool boundary = false;
        uint64_t newest_sequence = 0;
        while (AdvanceRun(c, read, ws, false)) {
            const int cmp = Slice(c.key.data, c.key.len).compare(
                Slice(c.reverse_key.data(), c.reverse_key.size()));
            if (cmp < 0) continue;
            if (cmp > 0) break;
            if (!boundary) {
                c.reverse_page = c.record_page;
                c.reverse_before = c.record_offset;
                boundary = true;
                newest_sequence = c.sequence;
            }
            if (c.sequence >= read_before) continue;
            const size_t selected_page = c.record_page;
            const size_t selected_offset = c.record_offset;
            return PositionRun(c, read, selected_page, selected_offset) &&
                   AdvanceRun(c, read, ws);
        }
        if (c.failed) return false;
        if (!boundary) { c.Corrupt("reverse-group-boundary"); return false; }
        c.exhausted = false;
        // Let the global merge encounter this invisible key in order. Eagerly
        // searching this source for a visible predecessor can scan its entire
        // prefix even when another source already has the winning key.
        c.key = MemSpan{c.reverse_key.data(), static_cast<uint32_t>(c.reverse_key.size())};
        c.value = {};
        c.sequence = newest_sequence;
        c.type = RecordType::kPut;
        return true;
    }
    c.exhausted = true;
    return false;
}

// One sorted run of index entries inside one memtable shard, or its sorted tail.
struct MemCursor {
    const Memtable* memtable = nullptr;
    const Memtable::OrderEntry* entries = nullptr;
    // Set-level merged view (immutable sets): entries carry their shard.
    const MemtableSet::MergedEntry* merged = nullptr;
    const std::vector<Memtable*>* shards = nullptr;
    uint32_t count = 0;
    uint32_t pos = 0;
    size_t tail_slot = SIZE_MAX;
    size_t tail_begin = 0, tail_end = 0, tail_capacity = 0;
    uint64_t read_before = UINT64_MAX;
    bool reverse = false;
    // Borrowed only for this ScanOnce, whose ReadOptions owns the bound.
    // Refills must use the same end as initial bounded tail selection.
    const Slice* end_bound = nullptr;
    uint64_t end_prefix = 0;
    uint32_t group_begin = 0, group_end = 0;
    const MemtableSlot* RecordAt(uint32_t index) const {
        if (merged) {
            const auto& e = merged[index];
            return (*shards)[e.shard]->RecordAtIndex(static_cast<size_t>(e.id) - 1);
        }
        return memtable->RecordAtIndex(static_cast<size_t>(entries[index].id) - 1);
    }
    bool TailLess(const Memtable::OrderEntry& a, const Memtable::OrderEntry& b) const {
        if (!reverse) return memtable->EntryLess(a, b);
        if (a.prefix != b.prefix) return a.prefix > b.prefix;
        const auto* ra = memtable->RecordAtIndex(static_cast<size_t>(a.id) - 1);
        const auto* rb = memtable->RecordAtIndex(static_cast<size_t>(b.id) - 1);
        const int cmp = Slice(ra->key, ra->key_len()).compare(Slice(rb->key, rb->key_len()));
        return cmp != 0 ? cmp > 0 : memtable->Sequence(*ra) > memtable->Sequence(*rb);
    }
    bool TailWithinEnd(const Memtable::OrderEntry& entry) const {
        if (!end_bound) return true;
        const MemSpan end{reinterpret_cast<const uint8_t*>(end_bound->data()),
                          static_cast<uint32_t>(end_bound->size())};
        const bool below = memtable->EntryKeyBelow(entry, end_prefix, end);
        return reverse ? !below : below; // lower inclusive, upper exclusive
    }
    void PreviousGroup() {
        pos = group_end - 1;
        const auto* last = RecordAt(pos);
        const Slice key(last->key, last->key_len());
        while (pos != 0) {
            const auto* previous = RecordAt(pos - 1);
            if (Slice(previous->key, previous->key_len()).compare(key) != 0) break;
            --pos;
        }
        group_begin = pos;
    }
    void ReverseStart() { reverse = true; group_end = count; PreviousGroup(); }
    bool Advance(ScanWorkspace& ws, uint64_t& tail_candidates,
                 const MemSpan* resolved_key = nullptr) {
        if (reverse && tail_slot == SIZE_MAX) {
            if (++pos < group_end) return true;
            if (group_begin == 0) return false;
            group_end = group_begin;
            PreviousGroup();
            return true;
        }
        ++pos;
        if (resolved_key && !reverse && pos < count) {
            const auto same = [&](size_t index) {
                const auto* record = RecordAt(static_cast<uint32_t>(index));
                return record->key_len() == resolved_key->len &&
                    (resolved_key->len == 0 ||
                     std::memcmp(record->key, resolved_key->data, resolved_key->len) == 0);
            };
            // The global merge already resolved this key. Its remaining
            // versions in this captured sorted view cannot affect the result.
            // Gallop only when the next entry is another version, then search
            // the bracket: long hot-key histories cost logarithmic work, and
            // the ordinary one-record-per-key path stays constant work.
            if (same(pos)) {
                size_t low = pos, high = pos + 1, step = 1;
                while (high < count && same(high)) {
                    low = high;
                    const size_t remaining = static_cast<size_t>(count) - high;
                    step = step > remaining / 2 ? remaining : step * 2;
                    high += step;
                }
                while (low + 1 < high) {
                    const size_t middle = low + (high - low) / 2;
                    if (same(middle)) low = middle; else high = middle;
                }
                pos = static_cast<uint32_t>(high);
            }
        }
        if (pos < count) return true;
        if (tail_slot == SIZE_MAX) return false;
        auto& tail = ws.tails[tail_slot];
        const auto previous = tail.back();
        tail.clear();
        const auto less = [this](const auto& a, const auto& b) {
            return TailLess(a, b);
        };
        // Tombstones and duplicate versions do not count toward the caller's
        // result limit. Refill the same bounded tail window when they consume
        // it; never materialize a second full memtable-sized record array.
        for (size_t i = tail_begin; i < tail_end; ++i) {
            if (read_before != UINT64_MAX &&
                memtable->Sequence(*memtable->RecordAtIndex(i)) >= read_before) continue;
            const auto entry = memtable->EntryFor(i);
            if (!TailWithinEnd(entry) || !less(previous, entry)) continue;
            if (resolved_key && !reverse) {
                const auto* record = memtable->RecordAtIndex(i);
                if (record->key_len() == resolved_key->len &&
                    (resolved_key->len == 0 ||
                     std::memcmp(record->key, resolved_key->data, resolved_key->len) == 0)) continue;
            }
            ++tail_candidates;
            if (tail.size() < tail_capacity) {
                tail.push_back(entry);
                std::push_heap(tail.begin(), tail.end(), less);
            } else if (less(entry, tail.front())) {
                std::pop_heap(tail.begin(), tail.end(), less);
                tail.back() = entry;
                std::push_heap(tail.begin(), tail.end(), less);
            }
        }
        if (tail.empty()) return false;
        std::sort_heap(tail.begin(), tail.end(), less);
        entries = tail.data();
        pos = 0;
        count = static_cast<uint32_t>(tail.size());
        return true;
    }
    const MemtableSlot* Record() const {
        return RecordAt(pos);
    }
    uint64_t Sequence(const MemtableSlot& record) const {
        const Memtable* source = merged ? (*shards)[merged[pos].shard] : memtable;
        return source->Sequence(record);
    }
};

struct HeapEntry {
    MemSpan key;
    uint64_t recency;
    uint32_t cursor;
    bool memtable;
    bool deferred = false;
};
// std::priority_queue is a max-heap; "greater" here means later in scan
// order: larger key, or equal key with LOWER recency (older version).
struct HeapLater {
    bool reverse = false;
    bool operator()(const HeapEntry& a, const HeapEntry& b) const {
        const int order = detail::CompareKeyBytes(a.key.data, a.key.len,
                                                  b.key.data, b.key.len);
        if (order != 0) return reverse ? order < 0 : order > 0;
        // Coverage is inclusive. Emit real records at the boundary before
        // activating a source that can contribute only strictly after it.
        if (a.deferred != b.deferred) return a.deferred;
        return a.recency < b.recency;
    }
};

// Retain capacity only for cursor metadata, never record data or captured
// owners. Nested scans and persistent iterators lease separate instances.
struct ScanCursorScratch {
    std::vector<RunCursor> runs;
    std::vector<MemCursor> mem;
    std::vector<HeapEntry> heap;
    std::vector<std::shared_ptr<const Memtable::OrderIndexState>> states;
    std::vector<std::shared_ptr<const MemtableSet::MergedOrderIndex>> merged;
};

}  // namespace

PageCache::Stats Database::GetPageCacheStats() const {
    if (!page_cache_) return PageCache::Stats{};
    auto stats = page_cache_->GetStats();
    stats.target_bytes = cache_target_bytes_.load(std::memory_order_relaxed);
    stats.write_headroom_bytes = cache_write_headroom_bytes_.load(std::memory_order_relaxed);
    stats.fill_bytes_per_sec = cache_fill_bps_.load(std::memory_order_relaxed);
    stats.drain_bytes_per_sec = cache_drain_bps_.load(std::memory_order_relaxed);
    return stats;
}

Database::ScanStats Database::GetScanStats() const {
    ScanStats s;
    s.scans = scan_stat_scans_.load(std::memory_order_relaxed);
    s.items = scan_stat_items_.load(std::memory_order_relaxed);
    s.memtable_items = scan_stat_memtable_items_.load(std::memory_order_relaxed);
    s.disk_items = scan_stat_disk_items_.load(std::memory_order_relaxed);
    s.runs_consulted = scan_stat_runs_.load(std::memory_order_relaxed);
    s.runs_deferred = scan_stat_runs_deferred_.load(std::memory_order_relaxed);
    s.runs_resumed = scan_stat_runs_resumed_.load(std::memory_order_relaxed);
    s.pages_read = scan_stat_pages_.load(std::memory_order_relaxed);
    s.page_bytes = scan_stat_page_bytes_.load(std::memory_order_relaxed);
    s.memtable_cursors = scan_stat_memtable_cursors_.load(std::memory_order_relaxed);
    s.memtable_tail_records = scan_stat_tail_records_.load(std::memory_order_relaxed);
    s.memtable_tail_candidates = scan_stat_tail_candidates_.load(std::memory_order_relaxed);
    s.memtable_index_builds = scan_stat_index_builds_.load(std::memory_order_relaxed);
    s.waves = scan_stat_waves_.load(std::memory_order_relaxed);
    s.pages_decoded = scan_stat_pages_decoded_.load(std::memory_order_relaxed);
    s.errors = scan_stat_errors_.load(std::memory_order_relaxed);
    s.cache_pages = scan_stat_cache_pages_.load(std::memory_order_relaxed);
    s.device_ops = scan_stat_device_ops_.load(std::memory_order_relaxed);
    s.device_ns = scan_stat_device_ns_.load(std::memory_order_relaxed);
    return s;
}

void Database::ReadScanPages(ScanPageRead* reads, size_t n,
                             void (*prepare)(void*), void* context) {
    AXIOM_READ_STAGE_SCOPE(page_stage, PageCacheAndDescriptors);
    struct Preparation {
        void (*function)(void*);
        void* context;
        std::exception_ptr failure;
        static void Run(void* opaque) noexcept {
            auto& work = *static_cast<Preparation*>(opaque);
            if (!work.function) return;
            const auto call = work.function;
            work.function = nullptr;
            try { call(work.context); }
            catch (...) { work.failure = std::current_exception(); }
        }
    } preparation{prepare, context, {}};
    if (n == 0) {
        Preparation::Run(&preparation);
        if (preparation.failure) std::rethrow_exception(preparation.failure);
        return;
    }
    absl::InlinedVector<uint64_t, 16> sstable_ids(n);
    // Prepare only requests that will reach the device. Cached and invalid
    // groups keep their result directly in reads; there is no second full
    // request array to initialize, compact, and copy back after completion.
    absl::InlinedVector<UringRead::Request, 16> issue;
    absl::InlinedVector<size_t, 16> issue_index;
    size_t wave_bytes = 0;
    // Pages at the front of each group served from the page cache; the device
    // read, if any, covers only the remaining suffix (still one contiguous I/O).
    absl::InlinedVector<size_t, 16> prefix(n, 0);
    for (size_t i = 0; i < n; ++i) {
        ScanPageRead& r = reads[i];
        const BucketMetadata& md = *r.metadata;
        const size_t sst_index = r.first_page / BucketMetadata::PAGES_PER_SSTABLE;
        const uint64_t fd_sst_id =
            md.sstable_ids.empty()
                ? static_cast<uint64_t>(sst_index)
                : md.sstable_ids[std::min(sst_index, md.sstable_ids.size() - 1)];
        sstable_ids[i] = fd_sst_id;
        r.result = -1;
        r.corrupt = false;
        // Page cache: serve the leading resident pages of the group from
        // memory and read only the missing suffix. A group's page count varies
        // with the scan length (uniform 1..100), so the same hot start key asks
        // for 2 pages one time and 3 the next; all-or-nothing matching measured
        // ~5% device-read savings at 1B where prefix matching is expected to
        // give the zipfian hot set (2026-09-05).
        // Immutable metadata supplies the cache identity. A resident page is
        // already copied under the cache's own lock and needs neither a file
        // descriptor pin nor pathname construction, just like ReadBucketPage.
        size_t cached = 0;
        if (page_cache_) {
            const uint64_t off0 = md.get_page_offset_in_sstable(r.first_page);
            size_t hit = 0;
            for (; hit < r.pages; ++hit) {
                const PageCache::Key k{md.fd_cache_incarnation, fd_sst_id, off0 + hit};
                if (!page_cache_->Lookup(k, r.buf + hit * kPageBytes)) break;
            }
            if (hit > 0) scan_stat_cache_pages_.fetch_add(hit, std::memory_order_relaxed);
            if (hit == r.pages) {
                r.result = static_cast<ssize_t>(r.pages * kPageBytes);
                continue;
            }
            cached = hit;
        }
        const size_t file_position = md.sstable_ids.empty() ? sst_index
            : std::min(sst_index, md.sstable_ids.size() - 1);
        // The already-held metadata owns this descriptor until every submitted
        // read drains, including failures. No second per-wave/page lease.
        const int read_fd = md.physical_view ? md.physical_view->ReadHandle(file_position) : -1;
        if (read_fd < 0) {
            r.corrupt = true;
            continue;
        }
        UringRead::Request request;
        request.fd = read_fd;
        request.buf = r.buf + cached * kPageBytes;
        request.len = (r.pages - cached) * kPageBytes;
        request.off = static_cast<off_t>(
            (md.get_page_offset_in_sstable(r.first_page) + cached) * kPageBytes);
        request.result = -1;
        prefix[i] = cached;
        issue.push_back(request);
        issue_index.push_back(i);
        wave_bytes += request.len;
    }
    // ONE SCHEDULED OPERATION PER WAVE. The scheduler's contract is that the
    // submitting thread claims capacity immediately before its operation; the
    // wave is that operation. Taking a permit per page group instead
    // (measured, 10M Workload E): 672K grants waited 1,389 s in aggregate,
    // 2.07 ms each against 167 us of device service, and kernel time reached
    // 307 s as 96 threads thrashed the admission mutex three times per scan.
    // It also deadlocks a single thread at depth one. One permit per wave
    // charges the wave's total bytes, so the throughput the depth controller
    // measures is still the bytes the device moved; only the inflight unit
    // becomes "one submission" rather than "one read".
    bool completion_integrity_failure = false;
    if (!issue.empty()) {
        // SCAN WAVES BYPASS SCHEDULER ADMISSION BY DEFAULT; AXIOM_SCAN_IO_SCHED=1
        // restores it for an A/B on one binary. Per-class accounting is kept
        // either way. MEASURED (10M Workload E, 96 threads, 16 malloc arenas,
        // adjacent arms, same binary): with admission 24,372 tx/s, without
        // 73,915 tx/s. With admission the learned productive depth settled at
        // 12 waves, 664K waves waited 1,300 s in aggregate (1.96 ms each)
        // against 174 us of device service, and kernel time reached 792 s on
        // the admission mutex/condvar. At 100M without admission the device
        // ran at 585K IOPS / 2.72 GB/s, i.e. at its fio ceiling, so the
        // scheduler was not protecting anything the device could not serve.
        // 2026-09-06: with AXIOM_SCAN_IO_SCHED=1 the wave is admitted as ONE
        // operation of class kScanRead that occupies issue.size() device
        // requests of depth when AXIOM_IO_SCHED_MODE=units (see IoScheduler::
        // Mode). Under the default `ops` mode it is still charged as one op,
        // which is the arm that measured 24K tx/s above. Whether scan reads
        // re-enter legacy admission remains opt-in. Latency mode only observes
        // foreground reads; its Acquire never waits or takes the admission
        // mutex, and needs these completions to steer background work.
        static const bool scheduled = [] {
            // Latency mode times foreground waves; pressure mode counts them
            // as outstanding foreground requests.
            if (IoScheduler::Instance().mode() == IoScheduler::Mode::kLatency ||
                IoScheduler::Instance().mode() == IoScheduler::Mode::kPressure)
                return true;
            const char* e = std::getenv("AXIOM_SCAN_IO_SCHED");
            return e && e[0] == '1';
        }();
        ssize_t moved = 0;
        uint64_t service_ns = 0;
        const auto issue_wave = [&] {
            AXIOM_READ_STAGE_SCOPE(read_stage, RawExtentMapping);
            const auto service_begin = std::chrono::steady_clock::now();
            UringRead::PreadBatchWithWork(issue.data(), issue.size(),
                prepare ? Preparation::Run : nullptr, &preparation, &shutdown_io_.diagnostics(),
                &completion_integrity_failure, &shutdown_io_);
            service_ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - service_begin).count());
        };
        if (scheduled) {
            auto& scheduler = IoScheduler::Instance();
            uint64_t transfers = issue.size();
            if (scheduler.mode() == IoScheduler::Mode::kPressure) {
                transfers = 0;
                for (const auto& request : issue)
                    transfers += scheduler.TransferUnits(request.len, shutdown_io_.max_transfer_bytes());
            }
            // The wave is admitted once, but its separate requests cannot
            // share rounding. A small request beside a large one still costs
            // a separate transfer. No submitted I/O shape changes here.
            if (transfers > UINT32_MAX) std::abort();
            auto scan_pressure = scheduler.mode() == IoScheduler::Mode::kPressure
                ? scan_compaction_pressure_.AcquireScan(transfers, [this] {
                    const auto now = std::chrono::steady_clock::now().time_since_epoch();
                    ObserveScanFoldPolicy(static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()));
                }) : ScanCompactionPressure::Scan{};
            IoScope io(IoAccount::kScanRead, wave_bytes,
                       static_cast<uint32_t>(transfers), shutdown_io_.max_transfer_bytes());
            issue_wave();
            for (size_t k = 0; k < issue.size(); ++k) {
                if (issue[k].result > 0) moved += issue[k].result;
            }
            io.Settle(moved);
        } else {
#if AXIOM_INSTRUMENT
            IoAccount::Counters& k = IoAccount::Instance()[IoAccount::kScanRead];
            k.inflight.fetch_add(1, std::memory_order_relaxed);
            const auto t0 = std::chrono::steady_clock::now();
#endif
            issue_wave();
            for (size_t k2 = 0; k2 < issue.size(); ++k2) {
                if (issue[k2].result > 0) moved += issue[k2].result;
            }
#if AXIOM_INSTRUMENT
            const uint64_t ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t0).count());
            k.inflight.fetch_sub(1, std::memory_order_relaxed);
            k.ops.fetch_add(1, std::memory_order_relaxed);
            k.bytes.fetch_add(moved > 0 ? static_cast<uint64_t>(moved) : 0,
                              std::memory_order_relaxed);
            k.busy_ns.fetch_add(ns, std::memory_order_relaxed);
#endif
        }
        // One completion per physical wave, including failed I/O, with no
        // service attributed to fully cached waves or scheduler admission.
        scan_stat_device_ns_.fetch_add(service_ns, std::memory_order_relaxed);
        scan_stat_device_ops_.fetch_add(1, std::memory_order_relaxed);
        // One update per issued wave, excluding cache bytes and independent
        // of diagnostic builds. Never subtract counters updated at different
        // operation boundaries to manufacture physical read traffic.
        if (moved > 0)
            scan_stat_device_bytes_.fetch_add(static_cast<uint64_t>(moved),
                                             std::memory_order_relaxed);
    }
    if (completion_integrity_failure) {
        // Every accepted read has drained before metadata owners can unwind.
        // Cached prefixes cannot hide an unidentified completion.
        for (size_t i = 0; i < n; ++i) {
            reads[i].result = -1;
            reads[i].corrupt = true;
        }
        scan_stat_waves_.fetch_add(1, std::memory_order_relaxed);
        throw IoShutdownError(EILSEQ);
    }
    // Fully cached/failed-open waves have no submitted group to run this work.
    Preparation::Run(&preparation);
    scan_stat_waves_.fetch_add(1, std::memory_order_relaxed);
    for (size_t issued = 0; issued < issue.size(); ++issued) {
        const size_t i = issue_index[issued];
        ScanPageRead& r = reads[i];
        r.result = issue[issued].result;
        // Populate the cache with pages the device just returned (full
        // cache hits were never queued here; a partial hit
        // inserts only the suffix that was read).
        if (r.result >= 0) {
            const BucketMetadata& md = *r.metadata;
            const uint64_t off0 =
                md.get_page_offset_in_sstable(r.first_page) + prefix[i];
            // A nonnegative short read (including zero or a whole-page
            // prefix) cannot fulfill this metadata-advertised extent.
            // Negative transport results retain their I/O classification.
            r.corrupt |= static_cast<size_t>(r.result) < issue[issued].len;
            const size_t got = static_cast<size_t>(r.result) / kPageBytes;
            size_t verified = 0;
            for (size_t p = 0; p < got; ++p) {
                const uint8_t* page = r.buf + (prefix[i] + p) * kPageBytes;
                if (!VerifyRecordPage(page, md.page_format)) {
                    r.corrupt = true;
                    break;
                }
                ++verified;
                const PageCache::Key k{md.fd_cache_incarnation, sstable_ids[i], off0 + p};
                if (page_cache_) page_cache_->Insert(k, page);
            }
            r.corrupt |= static_cast<size_t>(r.result) % kPageBytes != 0;
            // A speculative suffix must not invalidate complete records
            // in already verified pages. Expose only the verified prefix;
            // reaching the bad page rereads it and reports corruption.
            if (r.corrupt) r.result = static_cast<ssize_t>(verified * kPageBytes);
        }
        // A cached prefix is valid data whether or not the suffix read
        // succeeded: report prefix + suffix pages.
        if (prefix[i] > 0) {
            const ssize_t suffix = r.result > 0 ? r.result : 0;
            r.result = static_cast<ssize_t>(prefix[i] * kPageBytes) + suffix;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        const ScanPageRead& r = reads[i];
        if (r.result > 0) {
            stat_scan_page_reads_.fetch_add(
                static_cast<uint64_t>(r.result) / kPageBytes,
                std::memory_order_relaxed);
        }
    }
    if (preparation.failure) std::rethrow_exception(preparation.failure);
}

bool Database::Scan(const uint8_t* start_key, size_t start_len, size_t limit,
                    std::vector<ScanRecord>& out, std::error_code& error) {
    static thread_local ScanBuffer buffer;
    out.clear();
    if (!Scan(start_key, start_len, limit, buffer, error)) return false;
    out.reserve(buffer.entries.size());
    for (size_t i = 0; i < buffer.entries.size(); ++i) {
        ScanRecord rec;
        rec.key.assign(buffer.Key(i), buffer.Key(i) + buffer.entries[i].key_len);
        rec.value.assign(buffer.Value(i),
                         buffer.Value(i) + buffer.entries[i].value_len);
        out.push_back(std::move(rec));
    }
    return true;
}

bool Database::Scan(const uint8_t* start_key, size_t start_len, size_t limit,
                    ScanBuffer& out, std::error_code& error) {
    if (config_.record_format_version == kTypedRecordFormat) {
        const auto status = Scan({}, Slice(start_key, start_len), limit, &out);
        error.clear();
        if (!status.ok()) error = std::make_error_code(status.IsInvalidArgument()
            ? std::errc::invalid_argument : status.IsCorruption()
            ? std::errc::illegal_byte_sequence : std::errc::io_error);
        return status.ok();
    }
    for (;;) {
        uint64_t epoch;
        if (!range_write_epoch_.TryRead(epoch)) { std::this_thread::yield(); continue; }
        const bool found = ScanOnce(start_key, start_len, limit, out, error);
        if (error || range_write_epoch_.Unchanged(epoch)) return found;
    }
}

// One scan's captured sources, positioned cursors and merge state. ScanOnce
// runs a session to its first result. A forward iterator keeps its session
// between refills and continues the same merge instead of rebuilding it.
//
// WHY. Every refill used to repeat the whole setup: capture each memtable set,
// search every shard's ordered runs, filter the unindexed tails, lease and
// position every disk run and read its first pages. A 200-record StockLevel
// walk paid that five times (a one-row seek plus four 16 KiB slabs): 1.80 of
// its 4.85 ms of caller CPU was memtable positioning alone (exclusive stage
// attribution, 10-12 full run, measurement phase), and transaction throughput
// tracks caller CPU per commit across every full run.
//
// LIFETIME. Between calls a session holds no memtable reader credit, so flush
// retirement never waits on an idle iterator. It keeps its run metadata leases
// (physical reclamation is deferred exactly as within one call) and its own
// workspace. Resume re-registers on the current sets and continues only if
// every set it borrows records from is still registered and no set has been
// destroyed meanwhile (a destroyed set's address can be reused). Otherwise the
// iterator reopens a fresh session after its last returned key.
class Database::ScanSession {
public:
    ScanSession(Database& db, const uint8_t* key, size_t key_len, uint64_t snapshot_before,
                const ReadOptions* read_options, Slice key_prefix, bool backward, bool exclusive,
                bool unbounded, bool persistent)
        : db_(db), ws(*workspace_), start_vec(key, key + key_len),
          start_len(key_len), read_before(snapshot_before), options(read_options),
          prefix(key_prefix), reverse(backward), exclusive_start(exclusive),
          unbounded_start(unbounded), persistent_(persistent),
          runs(cursor_workspace_->runs), keep_states(cursor_workspace_->states),
          keep_merged(cursor_workspace_->merged), mem(cursor_workspace_->mem),
          heap(cursor_workspace_->heap, HeapLater{backward}) {
        start = MemSpan{StartKey(), static_cast<uint32_t>(start_len)};
        start_prefix = Memtable::KeyPrefix(StartKey(), static_cast<uint32_t>(start_len));
    }
    ~ScanSession() {
        heap.clear();
        mem.clear();
        keep_states.clear();
        keep_merged.clear();
        ReleaseSets();
        ReleaseRunLeases();
        runs.clear();
    }
    ScanSession(const ScanSession&) = delete;
    ScanSession& operator=(const ScanSession&) = delete;

    // The first call positions every source at the start key; later calls
    // continue the merge after the last record already returned.
    bool Fill(size_t limit, size_t max_bytes, ScanBuffer& out, std::error_code& error,
              ReadResolution* resolution);
    // No further record exists in the requested range.
    bool Finished() const { return finished_; }
    void Suspend() {
        ReleaseSets();
        ReleaseRunLeases();
    }
    bool Resume();

private:
    const uint8_t* StartKey() const {
        static constexpr uint8_t kEmpty[1] = {0};
        return start_vec.empty() ? kEmpty : start_vec.data();
    }
    void CaptureSets(absl::InlinedVector<MemtableSet*, 8>& sets);
    void ReleaseSets() {
        if (!sets_registered_) return;
        sets_registered_ = false;
        for (MemtableSet* set : reader_sets) if (set) set->ReleaseReader();
    }
    void AcquireRunLeases() {
        if (runs_leased_) return;
        runs_leased_ = true;
        for (const RunCursor& c : runs)
            db_.bucket_reader_refs_[c.bucket].fetch_add(1, std::memory_order_acq_rel);
    }
    void ReleaseRunLeases() {
        if (!runs_leased_) return;
        runs_leased_ = false;
        for (const RunCursor& c : runs)
            db_.bucket_reader_refs_[c.bucket].fetch_sub(1, std::memory_order_acq_rel);
    }
    bool Open(std::error_code& error);
    void Merge();
    bool Finish(std::error_code& error);
    std::optional<RangeTombstoneView> CoveredInterval(Slice key, uint64_t maximum) const;
    size_t PagesFor(const RunCursor& c, size_t first) const;
    bool IssueWave(RunCursor* primary, size_t first);
    template <bool FillExhausted>
    bool IssueWaveImpl(RunCursor* primary, size_t first);
    void PrepareMemory();
    void InitialWave(bool overlap_memory);
    bool AdvanceSource(RunCursor& c);
    bool HeadWithinEnd(const MemCursor& cursor) const;

    Database& db_;
    WorkspaceLease workspace_;
    ThreadScratch<ScanCursorScratch> cursor_workspace_;
    ScanWorkspace& ws;
    // The request. A persistent session outlives the caller's key buffer.
    std::vector<uint8_t> start_vec;
    size_t start_len;
    MemSpan start;
    uint64_t start_prefix = 0;
    uint64_t read_before;
    const ReadOptions* options;   // owned by the caller for the session's lifetime
    Slice prefix;                 // likewise
    bool reverse, exclusive_start, unbounded_start;
    bool persistent_;
    // The current call.
    ReadResolution* resolution = nullptr;
    ScanBuffer* out_ = nullptr;
    size_t limit = 0;
    size_t max_bytes = SIZE_MAX;
    // Captured sources.
    absl::InlinedVector<MemtableSet*, 8> reader_sets;
    bool sets_registered_ = false;
    uint64_t set_retirements_ = 0;
    std::vector<RunCursor>& runs;
    bool runs_leased_ = false;
    absl::InlinedVector<RangeTombstoneImage::Ptr, 8> range_images;
    uint64_t deferred_runs = 0;
    std::vector<std::shared_ptr<const Memtable::OrderIndexState>>& keep_states;
    std::vector<std::shared_ptr<const MemtableSet::MergedOrderIndex>>& keep_merged;
    std::vector<MemCursor>& mem;
    uint64_t tail_records = 0;
    uint64_t tail_candidates = 0;
    uint64_t builds_before = 0;
    size_t tail_slot = 0;
    absl::InlinedVector<ScanPageRead, 16> wave;
    absl::InlinedVector<std::pair<uint32_t, int>, 16> wave_targets;  // (cursor, slab)
    std::vector<uint8_t> range_seek_key;
    // Merge state, carried across calls.
    detail::ScanMergeHeap<HeapEntry, HeapLater> heap;
    bool failed = false;
    Status merge_status;
    std::shared_ptr<const MergeOperator> merge_operator;
    std::optional<MergeAccumulator> operands;
    std::vector<uint8_t> merge_key, merge_value;
    uint64_t operand_sequence = 0;
    bool last_was_deleted = false;
    std::vector<uint8_t> last_deleted_key;
    std::vector<uint8_t> last_emitted_key;   // the previous call's final record
    bool has_last_emitted = false;
    uint64_t mem_items = 0;
    uint64_t disk_items = 0;
    absl::InlinedVector<uint32_t, 16> resumed;
    std::vector<uint8_t> resume_key;
    bool opened_ = false;
    bool finished_ = false;
    // A full result stops with one head either consumed but not yet advanced,
    // or popped but not yet consumed. The next call settles it first.
    std::optional<HeapEntry> advance_head_;
    std::optional<HeapEntry> restore_head_;
    // Cumulative counters already added to the database's scan statistics.
    uint64_t reported_pages = 0, reported_decoded = 0, reported_mem_items = 0;
    uint64_t reported_disk_items = 0, reported_tail_candidates = 0, reported_consulted = 0;
};

void Database::ScanSession::CaptureSets(absl::InlinedVector<MemtableSet*, 8>& sets) {
    // ── Memtable sets: register as a reader, exactly as Get does. ──
    {
        static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
        auto& reader_slot = db_.reader_hazards_.Acquire(reader_lease);
        std::atomic<MemtableSet*>& my_rhazard = reader_slot.value;
        for (;;) {
            MemtableSet* p = db_.active_memtable_set_.load(std::memory_order_acquire);
            if (p == nullptr) break;
            my_rhazard.store(p, std::memory_order_release);
            if (db_.active_memtable_set_.load(std::memory_order_acquire) == p) {
                p->AddReader();
                my_rhazard.store(nullptr, std::memory_order_release);
                sets.push_back(p);
                break;
            }
            my_rhazard.store(nullptr, std::memory_order_release);
        }
    }
    static thread_local ReadableMemoryDomain::Lease memory_lease;
    ReadableMemoryDomain::Guard memory(db_.readable_memory_, memory_lease);
    if (memory.get()) for (auto* set : memory->sets) {
        if (std::find(sets.begin(), sets.end(), set) != sets.end()) continue;
        sets.push_back(set);
        set->AddReader();
    }
}

bool Database::ScanSession::Resume() {
    if (sets_registered_) return true;
    absl::InlinedVector<MemtableSet*, 8> current;
    CaptureSets(current);
    // Registration first, then the count: a set destroyed before this
    // registration has already advanced it (see MemtableSet::Retirements).
    bool valid = MemtableSet::Retirements() == set_retirements_;
    // A capture can name one set twice (rotation moves the active set into
    // the flush queue between the two registration steps), and every entry
    // holds its own credit. Match borrowed entries to new credits one for one
    // so each later release returns exactly the credit taken here.
    absl::InlinedVector<bool, 8> kept(current.size(), false);
    for (MemtableSet* held : reader_sets) {
        if (!valid) break;
        if (!held) continue;
        size_t match = 0;
        while (match < current.size() && (kept[match] || current[match] != held)) ++match;
        if (match == current.size()) valid = false;
        else kept[match] = true;
    }
    for (size_t i = 0; i < current.size(); ++i)
        if (!valid || !kept[i]) current[i]->ReleaseReader();
    if (!valid) return false;
    sets_registered_ = true;
    AcquireRunLeases();
    return true;
}

std::optional<RangeTombstoneView> Database::ScanSession::CoveredInterval(
        Slice key, uint64_t maximum) const {
    // Only a marker newer than the source's entire sequence envelope may
    // justify skipping its records. Other sources (including newer point
    // writes inside the interval) remain independently positioned in the heap.
    // Marker endpoints are borrowed from the same immutable leases as reads.
    std::optional<RangeTombstoneView> result;
    const auto include = [&](std::optional<RangeTombstoneView> marker) {
        if (!marker || marker->sequence <= maximum) return;
        if (!result || (reverse ? marker->begin.compare(result->begin) < 0 :
                                  marker->end.compare(result->end) > 0)) result = marker;
    };
    for (const auto& image : range_images)
        include(image->index().CoveringRange(key, read_before));
    for (const auto* set : reader_sets) {
        if (!set || set->GetMemtables().empty()) continue;
        const auto* table = set->GetMemtables().front();
        if (read_before <= table->SequenceBase()) continue;
        auto marker = table->RangeTombstones().CoveringRange(key, read_before - table->SequenceBase());
        if (marker) marker->sequence += table->SequenceBase();
        include(marker);
    }
    return result;
}

// Page-group size for a run: one page plus the run's expected share of the
// records still wanted. Sizes a read only; never a correctness input.
size_t Database::ScanSession::PagesFor(const RunCursor& c, size_t first) const {
    const size_t remaining =
        limit > out_->entries.size() ? limit - out_->entries.size() : 1;
    const double expected = remaining * c.share / std::max(1.0, ws.records_per_page);
    size_t k = 1 + static_cast<size_t>(expected + 0.5);
    k = std::min(k, kMaxPagesPerRead);
    // Never cross an SST file or the run's readable extent.
    const size_t in_sst = BucketMetadata::PAGES_PER_SSTABLE -
                          (first % BucketMetadata::PAGES_PER_SSTABLE);
    k = std::min(k, in_sst);
    if (first + k > c.readable_limit) k = c.readable_limit - first;
    return std::max<size_t>(k, 1);
}

// Issue one wave: the primary cursor's group at `first` into its standby
// slab, plus a standby prefetch for every other live cursor already on
// the last page of its buffer. A continuing forward walk can also refill the
// primary's exhausted active slab in this same wave. Both slabs already exist;
// their independent reads need not wait on successive device round trips.
bool Database::ScanSession::IssueWave(RunCursor* primary, size_t first) {
    // Bounded Scan calls retain their existing wave planning. Only a continuing
    // iterator can refill its consumed slab speculatively; choose once outside
    // the cursor loop so bounded scans do not execute the added planning work.
    return persistent_ ? IssueWaveImpl<true>(primary, first)
                       : IssueWaveImpl<false>(primary, first);
}

template <bool FillExhausted>
bool Database::ScanSession::IssueWaveImpl(RunCursor* primary, size_t first) {
    AXIOM_READ_STAGE_SCOPE(wave_stage, ScanPagePlanning);
    wave.clear();
    wave_targets.clear();
    for (uint32_t i = 0; i < runs.size(); ++i) {
        RunCursor& c = runs[i];
        size_t page_first = 0;
        if (&c == primary) {
            page_first = first;
        } else {
            if (reverse) continue;
            if (!c.AtBufferEnd() || c.cur_page == SIZE_MAX) continue;
            // Prefetch only when this run is likely to need another page
            // before the scan reaches its limit: its expected remaining
            // contribution (share of the records still wanted) must be at
            // least half a page. Unconditional prefetch read pages that
            // the merge never consumed (measured 10.75 pages per scan
            // against a floor near 8).
            {
                const size_t remaining =
                    limit > out_->entries.size() ? limit - out_->entries.size() : 0;
                const double expected_items = remaining * c.share;
                if (expected_items < 0.5 * std::max(1.0, ws.records_per_page))
                    continue;
            }
            // Standby must be free: an unread prefetch there is still
            // the pages this cursor will want next.
            if (c.slab_pages[c.active ^ 1] != 0 &&
                c.slab_first[c.active ^ 1] >= c.next_page) continue;
            page_first = c.next_page;
        }
        if (page_first >= c.readable_limit) {
            if (&c == primary) return false;
            continue;
        }
        const int target = c.active ^ 1;
        ScanPageRead r;
        r.metadata = c.metadata.get();
        r.first_page = page_first;
        r.pages = PagesFor(c, page_first);
        r.buf = c.slab[target];
        wave.push_back(r);
        wave_targets.push_back({i, target});
        if constexpr (FillExhausted) {
            const size_t following = page_first + r.pages;
            if (&c == primary && !reverse && has_last_emitted &&
                c.slab_pages[c.active] == kMaxPagesPerRead &&
                page_first == c.slab_first[c.active] + c.slab_pages[c.active] &&
                (c.slab_pages[target] == 0 ||
                 c.slab_first[target] + c.slab_pages[target] <= page_first) &&
                r.pages == kMaxPagesPerRead && following < c.readable_limit) {
                // The consumed heap head no longer borrows this slab. A record
                // spanning a refill can still have fields in it: preserve those
                // before submission, rather than after the new bytes arrive.
                c.PreserveInPageFields();
                ScanPageRead next;
                next.metadata = c.metadata.get();
                next.first_page = following;
                next.pages = PagesFor(c, following);
                next.buf = c.slab[c.active];
                wave.push_back(next);
                wave_targets.push_back({i, c.active});
            }
        }
    }
    db_.ReadScanPages(wave.data(), wave.size());
    bool primary_ok = primary == nullptr;
    for (size_t k = 0; k < wave.size(); ++k) {
        RunCursor& c = runs[wave_targets[k].first];
        const int target = wave_targets[k].second;
        const ScanPageRead& r = wave[k];
        const bool demanded = &c == primary && (!FillExhausted || r.first_page == first);
        const size_t got = r.result > 0
            ? static_cast<size_t>(r.result) / kPageBytes : 0;
        if (got == 0) {
            if (demanded) { c.corrupt = r.corrupt; c.Fail(r.corrupt ? "page-checksum" : "wave-read"); }
            c.slab_pages[target] = 0;
            continue;
        }
        c.slab_first[target] = r.first_page;
        c.slab_pages[target] = got;
        c.pages_read += got;
        if (demanded) primary_ok = true;
    }
    return primary_ok;
}

bool Database::ScanSession::HeadWithinEnd(const MemCursor& cursor) const {
    if (!options) return true;
    const auto& end = reverse ? options->iterate_lower_bound : options->iterate_upper_bound;
    if (!end) return true;
    const MemtableSlot* record = cursor.Record();
    const int cmp = Slice(record->key, record->key_len()).compare(*end);
    // The positioned head is the remaining minimum (forward) or maximum
    // key (reverse), even when its newest version is snapshot-invisible.
    return reverse ? cmp >= 0 : cmp < 0; // lower inclusive, upper exclusive
}

// ── Memtable cursors over the ordered views. ──
void Database::ScanSession::PrepareMemory() {
    AXIOM_READ_STAGE_SCOPE(memory_stage, ScanMemoryViews);
    uint64_t active_runs = 0, active_tails = 0, sealed_merged = 0, sealed_runs = 0, sealed_tails = 0, sets = 0;
    for (MemtableSet*& held_set : reader_sets) {
        MemtableSet* const set = held_set;
        if (!set) continue;
        ++sets;
        const bool sealed = set->IsLocked();
        const size_t first_cursor = mem.size();
        const size_t first_state = keep_states.size();
        const size_t first_merged = keep_merged.size();
        // Range markers are installed privately in the first shard before
        // publication. Their endpoints and coverage may outlive point
        // cursors, so keep every range-bearing owner until the session ends.
        const bool has_ranges = !set->GetMemtables().empty() &&
            !set->GetMemtables().front()->RangeTombstones().empty();
        const auto release_empty_owner = [&] {
            if (has_ranges || mem.size() != first_cursor) return;
            // Drop this set's exact captured-view span before returning its
            // reader credit: retained index arrays must not outlive the
            // reservation that funded them. No cursor borrows these views.
            keep_states.resize(first_state);
            keep_merged.resize(first_merged);
            held_set = nullptr;
            set->ReleaseReader();
        };
        // Immutable sets: one merged cursor for the whole set when available.
        if (auto merged = set->MergedOrder(read_before == UINT64_MAX)) {
            const std::vector<Memtable*>& shards = set->GetMemtables();
            const MemtableSet::MergedEntry* lo = merged->entries.data();
            const MemtableSet::MergedEntry* hi = lo + merged->entries.size();
            const uint64_t seek_prefix = start_prefix;
            if (reverse && !unbounded_start) {
                hi = std::upper_bound(lo, hi, start,
                    [&shards](const MemSpan& s, const MemtableSet::MergedEntry& e) {
                        const auto* r = shards[e.shard]->RecordAtIndex(static_cast<size_t>(e.id) - 1);
                        return MemSpanLess(s, MemSpan{r->key, r->key_len()});
                    });
            } else if (!reverse && start_len != 0) {
                lo = std::lower_bound(
                    lo, hi, start,
                    [&shards, seek_prefix](const MemtableSet::MergedEntry& e,
                                            const MemSpan& s) {
                        if (e.prefix != seek_prefix) return e.prefix < seek_prefix;
                        const MemtableSlot* r =
                            shards[e.shard]->RecordAtIndex(static_cast<size_t>(e.id) - 1);
                        return MemSpanLess(MemSpan{r->key, r->key_len()}, s);
                    });
            }
            if (lo != hi) {
                MemCursor c;
                c.merged = lo;
                c.shards = &shards;
                c.count = static_cast<uint32_t>(hi - lo);
                c.pos = 0;
                if (reverse) c.ReverseStart();
                if (HeadWithinEnd(c)) mem.push_back(c);
            }
            sealed_merged += mem.size() - first_cursor;
            keep_merged.push_back(std::move(merged));
            release_empty_owner();
            continue;
        }
        set->CountScanSearch();
        for (Memtable* mt : set->GetMemtables()) {
            const size_t published = mt->PublishedRecordCount();
            if (published == 0) continue;
            std::shared_ptr<const Memtable::OrderIndexState> state =
                mt->OrderIndex(published);
            size_t indexed = 0;
            if (state) {
                indexed = state->indexed_records;
                const uint64_t seek_prefix = start_prefix;
                const size_t first_run_cursor = mem.size();
                for (const Memtable::OrderRun& run : state->runs) {
                    const Memtable::OrderEntry* lo = run.entries.get();
                    const Memtable::OrderEntry* hi = lo + run.count;
                    if (reverse && !unbounded_start) {
                        hi = std::upper_bound(lo, hi, start,
                            [mt](const MemSpan& s, const Memtable::OrderEntry& e) {
                                const auto* r = mt->RecordAtIndex(static_cast<size_t>(e.id) - 1);
                                return MemSpanLess(s, MemSpan{r->key, r->key_len()});
                            });
                    } else if (!reverse && start_len != 0) {
                        lo = std::lower_bound(
                            lo, hi, start,
                            [mt, seek_prefix](const Memtable::OrderEntry& e,
                                               const MemSpan& s) {
                                return mt->EntryKeyBelow(e, seek_prefix, s);
                            });
                    }
                    if (lo == hi) continue;
                    MemCursor c;
                    c.memtable = mt;
                    c.entries = lo;
                    c.count = static_cast<uint32_t>(hi - lo);
                    c.pos = 0;
                    if (reverse) c.ReverseStart();
                    if (HeadWithinEnd(c)) mem.push_back(c);
                }
                (sealed ? sealed_runs : active_runs) += mem.size() - first_run_cursor;
                keep_states.push_back(std::move(state));
            }
            if (indexed < published) {
                // Records published since the last build: a linear filter,
                // normally a handful because every scan extends the index.
                // This cursor can contribute at most `limit` records, so keep
                // only the `limit` smallest matching entries in a bounded
                // max-heap while walking. The first scans after a load see
                // whole shards unindexed; materialising every match there
                // (~47K entries per shard) was the 714 MB arena RSS peak at
                // 100M. Bounded selection never allocates beyond `limit`.
                // A persistent session's later calls continue past this one's
                // limit, so it selects the same window as a point merge read.
                std::vector<Memtable::OrderEntry>& tail = ws.Tail(tail_slot++);
                MemCursor order;
                order.memtable = mt;
                order.reverse = reverse;
                if (options) {
                    const auto& end = reverse ? options->iterate_lower_bound : options->iterate_upper_bound;
                    if (end) {
                        order.end_bound = &*end;
                        order.end_prefix = Memtable::KeyPrefix(
                            reinterpret_cast<const uint8_t*>(end->data()), static_cast<uint32_t>(end->size()));
                    }
                }
                const size_t tail_limit = persistent_ || (resolution && resolution->exact_key) ?
                    kSlabBytes / sizeof(Memtable::OrderEntry) :
                    std::min(limit, kSlabBytes / sizeof(Memtable::OrderEntry));
                const auto less = [&order](const Memtable::OrderEntry& a,
                                       const Memtable::OrderEntry& b) {
                    return order.TailLess(a, b);
                };
                for (size_t idx = indexed; idx < published; ++idx) {
                    if (read_before != UINT64_MAX &&
                        mt->Sequence(*mt->RecordAtIndex(idx)) >= read_before) continue;
                    const Memtable::OrderEntry e = mt->EntryFor(idx);
                    // Reject the end of the requested interval before heap
                    // selection. Narrow iterators otherwise sort a slab of
                    // unrelated records from every shard on every refill.
                    if (!order.TailWithinEnd(e)) continue;
                    if (reverse && !unbounded_start) {
                        const auto* r = mt->RecordAtIndex(idx);
                        if (MemSpanLess(start, MemSpan{r->key, r->key_len()})) continue;
                    } else if (!reverse && start_len != 0 && mt->EntryKeyBelow(e, start_prefix, start))
                        continue;
                    ++tail_candidates;
                    if (tail.size() < tail_limit) {
                        tail.push_back(e);
                        std::push_heap(tail.begin(), tail.end(), less);
                    } else if (less(e, tail.front())) {
                        std::pop_heap(tail.begin(), tail.end(), less);
                        tail.back() = e;
                        std::push_heap(tail.begin(), tail.end(), less);
                    }
                }
                tail_records += published - indexed;
                if (!tail.empty()) {
                    std::sort_heap(tail.begin(), tail.end(), less);
                    MemCursor c = order;
                    c.entries = tail.data();
                    c.tail_slot = tail_slot - 1;
                    c.tail_begin = indexed;
                    c.tail_end = published;
                    c.tail_capacity = tail_limit;
                    c.read_before = read_before;
                    c.reverse = reverse;
                    c.count = static_cast<uint32_t>(tail.size());
                    c.pos = 0;
                    mem.push_back(c);
                    ++(sealed ? sealed_tails : active_tails);
                }
            }
        }
        release_empty_owner();
    }
    db_.scan_stat_memtable_cursors_.fetch_add(mem.size(), std::memory_order_relaxed);
    db_.scan_stat_mem_active_runs_.fetch_add(active_runs, std::memory_order_relaxed);
    db_.scan_stat_mem_active_tails_.fetch_add(active_tails, std::memory_order_relaxed);
    db_.scan_stat_mem_sealed_merged_.fetch_add(sealed_merged, std::memory_order_relaxed);
    db_.scan_stat_mem_sealed_runs_.fetch_add(sealed_runs, std::memory_order_relaxed);
    db_.scan_stat_mem_sealed_tails_.fetch_add(sealed_tails, std::memory_order_relaxed);
    db_.scan_stat_mem_sets_.fetch_add(sets, std::memory_order_relaxed);
    db_.scan_stat_tail_records_.fetch_add(tail_records, std::memory_order_relaxed);
    db_.scan_stat_index_builds_.fetch_add(Memtable::OrderIndexBuilds() - builds_before,
                                          std::memory_order_relaxed);
}

// ── Prime active runs together; covered sources stay I/O-free. ──
// Reused at the first coverage boundary to activate ALL deferred sources
// in one batch, rather than serializing a separate round trip per source.
void Database::ScanSession::InitialWave(bool overlap_memory) {
    AXIOM_READ_STAGE_SCOPE(wave_stage, ScanPagePlanning);
    wave.clear();
    wave_targets.clear();
    for (uint32_t i = 0; i < runs.size(); ++i) {
        RunCursor& c = runs[i];
        if (c.deferred || c.initial_read_done || c.exhausted) continue;
        c.initial_read_done = true;
        // Start at the first page that can begin a record at or after the
        // candidate, so the wave reads useful pages.
        if (!SeekEntryPage(c)) continue;
        const size_t p = c.next_page;
        ScanPageRead r;
        r.metadata = c.metadata.get();
        r.first_page = p;
        r.pages = PagesFor(c, p);
        r.buf = c.slab[1];
        wave.push_back(r);
        wave_targets.push_back({i, 1});
    }
    db_.ReadScanPages(wave.data(), wave.size(), overlap_memory ? +[](void* context) {
        static_cast<ScanSession*>(context)->PrepareMemory();
    } : nullptr, overlap_memory ? this : nullptr);
    for (size_t k = 0; k < wave.size(); ++k) {
        RunCursor& c = runs[wave_targets[k].first];
        const ScanPageRead& r = wave[k];
        const size_t got = r.result > 0
            ? static_cast<size_t>(r.result) / kPageBytes : 0;
        if (got == 0) { c.corrupt = r.corrupt; c.Fail(r.corrupt ? "page-checksum" : "first-wave-read"); continue; }
        c.slab_first[1] = r.first_page;
        c.slab_pages[1] = got;
        c.pages_read += got;
    }
}

bool Database::ScanSession::AdvanceSource(RunCursor& c) {
    const auto read_into = [this](RunCursor& cursor, size_t first) -> bool {
        return IssueWave(&cursor, first);
    };
    for (;;) {
        if (!(reverse ? AdvanceReverseRun(c, read_into, ws, read_before) : AdvanceRun(c, read_into, ws)))
            return false;
        if (c.range_seek) {
            const int cmp = Slice(c.key.data, c.key.len).compare(Slice(c.seek_key.data, c.seek_key.len));
            if (reverse ? cmp >= 0 : cmp < 0 || (c.range_seek_exclusive && cmp == 0)) continue;
            c.range_seek = false;
        }
        Slice target;
        if (const auto* covered = c.CoveredRange(c.key, reverse)) {
            const auto& bound = reverse ? covered->first : covered->second;
            target = {bound.data(), bound.size()};
            c.range_seek_exclusive = true; // Compaction coverage is inclusive.
        } else {
            const uint64_t maximum = c.metadata->record_format == kTypedRecordFormat ?
                std::min(c.metadata->record_max_seq, c.metadata->point_max_seq) : c.recency;
            const auto tombstone = CoveredInterval(Slice(c.key.data, c.key.len), maximum);
            if (!tombstone) return true;
            target = reverse ? tombstone->begin : tombstone->end;
            c.range_seek_exclusive = false; // Range tombstone end is exclusive.
        }
        range_seek_key.clear();
        if (!target.empty()) range_seek_key.assign(target.data(), target.data() + target.size());
        const size_t page = c.metadata->find_candidate_page(range_seek_key);
        // Reset decode position, retaining the same physical lease and
        // bounded page slabs. The borrowed target outlives this cursor.
        c.key_ref = {}; c.value_ref = {}; c.key = {}; c.value = {};
        c.scratch.clear(); c.offset = kPageBytes; c.page = nullptr;
        c.cur_page = SIZE_MAX; c.entry_chunk = nullptr;
        c.next_page = page == SIZE_MAX ? 0 : page;
        c.seek_key = {reinterpret_cast<const uint8_t*>(target.data()), static_cast<uint32_t>(target.size())};
        c.rewind_group = true; c.range_seek = true;
        c.reverse_page = page; c.reverse_before = kPageBytes;
        c.reverse_offsets_page = SIZE_MAX; c.reverse_offsets.clear();
        c.exhausted = reverse && page == SIZE_MAX;
    }
}

bool Database::ScanSession::Open(std::error_code& error) {
    AXIOM_READ_STAGE_SCOPE(scan_stage, ScanLeases);
    // ── 1. Memtable sets: register as a reader, exactly as Get does. ──
    CaptureSets(reader_sets);
    sets_registered_ = true;
    set_retirements_ = MemtableSet::Retirements();

    // ── 2. Published runs: lease one immutable metadata view. ──
    static const bool defer_covered = [] {
        const char* e = std::getenv("AXIOM_SCAN_DEFER_COVERED");
        return e == nullptr || e[0] != '0';
    }();
    {
        static thread_local ReadMetadataDomain::Lease metadata_lease;
        ReadMetadataDomain::Guard view(db_.read_metadata_, metadata_lease);
        const auto& bucket_metadata_ = view->buckets;
        const auto& bucket_route_range_redirects_ = view->range_redirects;
        const auto& bucket_scan_range_redirects_ = view->scan_redirects;
        const auto& bottom_transition_ = view->bottom;
        // Resolve only exact source->output relationships, never infer
        // coverage from recency or from an unsuccessful fence lookup. Require
        // the output to be in this same immutable, physically leased snapshot.
        const auto capture_coverage = [&](RunCursor& cursor, uint16_t source, uint16_t output,
                                          const BucketMetadataRanges& ranges) {
            const auto target = bucket_metadata_.find(output);
            if (source == output || target == bucket_metadata_.end()) return;
            // Keep the covering output active. Chained transitions take the
            // ordinary read path instead of depending on another deferred run.
            if (bucket_route_range_redirects_.contains(output) ||
                bucket_scan_range_redirects_.contains(output) ||
                (bottom_transition_.active &&
                 bottom_transition_.old_bucket == output)) return;
            const auto& destination = *target->second;
            if ((destination.record_format == kTypedRecordFormat ? destination.record_base_seq :
                    destination.published_max_seq) >= read_before) return;
            cursor.covered_by = target->second;
            if (ranges != destination.published_key_ranges) {
                // A narrower redirect authorizes only its intersection with
                // durable output coverage. Own copied endpoints only in this
                // unusual case; ordinary publication shares the output image.
                cursor.coverage_intersection = std::make_unique<BucketMetadataRanges>();
                for (const auto& range : ranges) for (const auto& published : destination.published_key_ranges) {
                    const auto& first = std::max(range.first, published.first);
                    const auto& last = std::min(range.second, published.second);
                    if (first <= last) cursor.coverage_intersection->emplace_back(first, last);
                }
                std::sort(cursor.coverage_intersection->begin(), cursor.coverage_intersection->end());
            }
            if (!defer_covered || reverse) return;
            if (const auto* range = cursor.CoveredRange(start, false))
                cursor.deferred_through = {range->second.data(), static_cast<uint32_t>(range->second.size())};
            cursor.deferred = cursor.deferred_through.data != nullptr;
            deferred_runs += cursor.deferred;
        };
        runs.reserve(bucket_metadata_.size());
        for (const auto& [bucket, md] : bucket_metadata_) {
            if (md->range_tombstones) range_images.push_back(md->range_tombstones);
            if (md->sstable_ids.empty()) continue; // Range-only ownership needs no page cursor.
            if ((md->record_format == kTypedRecordFormat ? md->record_base_seq :
                                                          md->published_max_seq) >= read_before) continue;
            RunCursor c;
            c.metadata = md;
            c.page_end = RecordPageEnd(md->page_format);
            c.bucket = bucket;
            {
                const auto redirect = bucket_route_range_redirects_.find(bucket);
                if (redirect != bucket_route_range_redirects_.end()) {
                    capture_coverage(c, bucket, redirect->second.output, redirect->second.ranges);
                } else if (const auto scan_redirect =
                               bucket_scan_range_redirects_.find(bucket);
                           scan_redirect != bucket_scan_range_redirects_.end()) {
                    const auto target = bucket_metadata_.find(scan_redirect->second);
                    if (target != bucket_metadata_.end())
                        capture_coverage(c, bucket, scan_redirect->second,
                            target->second->published_key_ranges);
                } else if (bottom_transition_.active &&
                           bottom_transition_.old_bucket == bucket) {
                    capture_coverage(c, bucket, bottom_transition_.new_bucket,
                        bottom_transition_.ranges);
                }
            }
            runs.push_back(std::move(c));
        }
        AcquireRunLeases();
    }
    // Sequence authority travels with the physical view. The allocator may
    // already describe a later incarnation of this routing ID.
    for (RunCursor& c : runs) c.recency = c.metadata->published_max_seq;
    AXIOM_READ_STAGE_SWITCH(scan_stage, ScanPagePlanning);

    // ── 3. Position every run cursor from its fences (no I/O yet). ──
    size_t total_pages = 0;
    for (RunCursor& c : runs) total_pages += c.metadata->num_pages();
    for (size_t i = 0; i < runs.size(); ++i) {
        RunCursor& c = runs[i];
        c.slab[0] = ws.Slab(2 * i);
        c.slab[1] = ws.Slab(2 * i + 1);
        if (c.slab[0] == nullptr || c.slab[1] == nullptr) {
            error = std::make_error_code(std::errc::not_enough_memory);
            db_.scan_stat_errors_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const BucketMetadata& md = *c.metadata;
        c.fence_limit = md.fence_pages();
        c.readable_limit = md.num_pages();
        c.share = total_pages ? static_cast<double>(md.num_pages()) / total_pages : 0.0;
        if (c.deferred) continue;
        size_t candidate = (!reverse && start_len == 0) ? SIZE_MAX : md.find_candidate_page(start_vec);
        if (reverse) {
            if (unbounded_start) candidate = md.previous_valid_page(c.fence_limit);
            c.reverse_page = candidate;
            c.exhausted = candidate == SIZE_MAX;
        }
        // SIZE_MAX: the start key precedes the run's first key (or the run is
        // empty), so the cursor begins at the first page that holds a record.
        c.next_page = candidate == SIZE_MAX ? 0 : candidate;
        c.seek_key = start;
        c.offset = kPageBytes;
    }
    db_.scan_stat_runs_.fetch_add(runs.size(), std::memory_order_relaxed);
    AXIOM_READ_STAGE_SCAN_RUNS(runs.size());

    // ── 4./5. Memory views overlap the first independent disk wave. ──
    // Sources were captured before submission. Their ordered views/tails use
    // separate CPU buffers, so no visibility or lifetime rule requires waiting
    // for their construction before issuing the first independent disk reads.
    builds_before = Memtable::OrderIndexBuilds();
    InitialWave(true);
    AXIOM_READ_STAGE_SWITCH(scan_stage, ScanPositionAndMerge);

    // ── 6. Prime the heap: first record >= start from every cursor. ──
    for (uint32_t i = 0; i < mem.size(); ++i) {
        const MemtableSlot* r = mem[i].Record();
        heap.append(HeapEntry{MemSpan{r->key, r->key_len()},
                            mem[i].Sequence(*r), i, true});
    }
    for (uint32_t i = 0; i < runs.size(); ++i) {
        RunCursor& c = runs[i];
        if (c.deferred) {
            heap.append(HeapEntry{c.deferred_through, c.recency, i, false, true});
            continue;
        }
        while (AdvanceSource(c)) {
            if (reverse ? (unbounded_start || !MemSpanLess(start, c.key)) :
                          (start_len == 0 || !MemSpanLess(c.key, start))) {
                heap.append(HeapEntry{c.key, c.sequence, i, false});
                break;
            }
        }
        if (c.failed) { failed = true; break; }
    }
    heap.heapify();
    return true;
}

// ── 7. Merge newest-first per key until the limit. ──
// Emit into the caller's flat buffer; the last emitted key is addressed by
// offset there, so duplicate detection allocates nothing either.
void Database::ScanSession::Merge() {
    ScanBuffer& out = *out_;
    auto emit = [&](const MemSpan& k, const MemSpan& v) {
        if (static_cast<size_t>(k.len) + v.len > UINT32_MAX - out.bytes.size()) {
            merge_status = Status::InvalidArgument("ScanBuffer exceeds 32-bit offsets");
            return;
        }
        ScanBuffer::Entry e;
        e.key_offset = static_cast<uint32_t>(out.bytes.size());
        e.key_len = k.len;
        out.bytes.insert(out.bytes.end(), k.data, k.data + k.len);
        e.value_offset = static_cast<uint32_t>(out.bytes.size());
        e.value_len = v.len;
        out.bytes.insert(out.bytes.end(), v.data, v.data + v.len);
        out.entries.push_back(e);
    };
    const auto covering_sequence = [&](MemSpan key) {
        const Slice user_key(key.data, key.len);
        std::optional<uint64_t> newest;
        const auto include = [&](std::optional<uint64_t> sequence) {
            if (sequence && (!newest || *sequence > *newest)) newest = sequence;
        };
        for (const auto& image : range_images)
            include(image->index().CoveringSequence(user_key, read_before));
        for (const auto* set : reader_sets) {
            if (!set || set->GetMemtables().empty()) continue;
            include(set->GetMemtables().front()->CoveringRangeSequence(user_key, read_before));
        }
        return newest;
    };
    if (resolution && resolution->exact_key) {
        const auto range = covering_sequence(start);
        if (range) resolution->sequence = *range;
    }
    const auto same_key = [](const MemSpan& k, const uint8_t* data, size_t len) {
        return k.len == len && (k.len == 0 || std::memcmp(k.data, data, k.len) == 0);
    };
    auto is_duplicate = [&](const MemSpan& k) {
        if (last_was_deleted)
            return same_key(k, last_deleted_key.data(), last_deleted_key.size());
        if (out.entries.empty())
            return has_last_emitted &&
                same_key(k, last_emitted_key.data(), last_emitted_key.size());
        const ScanBuffer::Entry& last = out.entries.back();
        return same_key(k, out.bytes.data() + last.key_offset, last.key_len);
    };
    const auto result_full = [&] {
        return out.entries.size() == limit || (!out.entries.empty() &&
            out.bytes.size() + out.entries.size() * sizeof(ScanBuffer::Entry) >= max_bytes);
    };
    const auto finish_merge = [&](const Slice* base) {
        merge_status = operands->Resolve(base, &merge_value);
        if (merge_status.ok()) {
            emit({merge_key.data(), static_cast<uint32_t>(merge_key.size())},
                 {merge_value.data(), static_cast<uint32_t>(merge_value.size())});
            last_was_deleted = false;
        }
        operands.reset(); merge_operator.reset();
    };
    const auto consume = [&](MemSpan key, MemSpan value, uint64_t sequence, RecordType type, bool memory) {
        if (resolution && resolution->exact_key &&
            (resolution->sequence == kNoRecordSequence || sequence > resolution->sequence))
            resolution->sequence = sequence;
        const auto range = covering_sequence(key);
        const bool deleted = IsDeletion(type) || (range && sequence < *range);
        if (operands) {
            if (sequence >= operand_sequence) return; // Equal-sequence publication copies.
            operand_sequence = sequence;
            if (deleted) finish_merge(nullptr);
            else if (type == RecordType::kMerge) merge_status = operands->AddOlder({value.data, value.len});
            else { const Slice base(value.data, value.len); finish_merge(&base); }
        } else if (deleted) {
            last_was_deleted = true;
            last_deleted_key.assign(key.data, key.data + key.len);
        } else if (type == RecordType::kMerge) {
            if (reverse) {
                uint64_t resolved_sequence;
                merge_status = db_.ResolveMergeRead(read_before, Slice(key.data, key.len),
                                                    &merge_value, &resolved_sequence);
                if (merge_status.ok()) {
                    emit(key, {merge_value.data(), static_cast<uint32_t>(merge_value.size())});
                    last_was_deleted = false;
                }
            } else {
                Slice user_key;
                merge_operator = db_.config_.merge_operators ?
                    db_.config_.merge_operators->Lookup(Slice(key.data, key.len), &user_key) : nullptr;
                if (!merge_operator) { merge_status = Status::Corruption("merge record has no registered operator"); return; }
                const size_t family_prefix = key.len - user_key.size();
                merge_key.assign(key.data, key.data + key.len);
                operands.emplace(*merge_operator,
                    Slice(merge_key.empty() ? nullptr : merge_key.data() + family_prefix, user_key.size()));
                operand_sequence = sequence;
                merge_status = operands->AddOlder({value.data, value.len});
            }
        } else {
            emit(key, value);
            last_was_deleted = false;
        }
        if (memory) ++mem_items; else ++disk_items;
    };
    const auto advance = [&](const HeapEntry& top) {
        // Only a completed value/deletion authorizes dropping the rest of a
        // key. Invisible versions and unresolved merge operands still need
        // their older versions. Captured views/leases remain held throughout.
        const bool resolved = !reverse && !operands && is_duplicate(top.key);
        if (top.memtable) {
            MemCursor& c = mem[top.cursor];
            if (c.Advance(ws, tail_candidates, resolved ? &top.key : nullptr)) {
                const MemtableSlot* r = c.Record();
                heap.push(HeapEntry{MemSpan{r->key, r->key_len()},
                                    c.Sequence(*r),
                                    top.cursor, true});
            }
        } else {
            RunCursor& c = runs[top.cursor];
            if (resolved && c.metadata->has_multi_versions) {
                // Fences select the rightmost record-start page at or below
                // this key. We already resolved its visible value, so jump
                // over intervening history without rewinding to its beginning.
                // Copy the key before a slab refill can invalidate top.key.
                range_seek_key.clear();
                if (top.key.len != 0)
                    range_seek_key.assign(top.key.data, top.key.data + top.key.len);
                const size_t last = c.metadata->find_candidate_page(range_seek_key);
                if (last != SIZE_MAX && last > c.cur_page) {
                    c.key_ref = {}; c.value_ref = {}; c.key = {}; c.value = {};
                    c.scratch.clear(); c.page = nullptr; c.cur_page = SIZE_MAX;
                    c.offset = c.page_end; c.next_page = last;
                    c.entry_chunk = nullptr; c.rewind_group = false;
                }
            }
            // The emitted copy is complete; the page may now change.
            while (AdvanceSource(c)) {
                if (resolved && is_duplicate(c.key)) continue;
                heap.push(HeapEntry{c.key, c.sequence, top.cursor, false});
                break;
            }
            if (c.failed) failed = true;
        }
    };
    // Settle the head the previous call left when its result filled.
    if (advance_head_) {
        const HeapEntry top = *advance_head_;
        advance_head_.reset();
        advance(top);
    }
    if (restore_head_) {
        heap.push(*restore_head_);
        restore_head_.reset();
    }
    while (!failed && merge_status.ok() && !heap.empty() && out.entries.size() < limit &&
           (out.entries.empty() || out.bytes.size() + out.entries.size() * sizeof(ScanBuffer::Entry) < max_bytes)) {
        HeapEntry top = heap.top();
        heap.pop();
        if (operands && Slice(top.key.data, top.key.len).compare(Slice(merge_key.data(), merge_key.size())) != 0) {
            finish_merge(nullptr);
            if (!merge_status.ok() || result_full()) { restore_head_ = top; break; }
        }
        if (resolution && resolution->exact_key &&
            Slice(top.key.data, top.key.len).compare(*resolution->exact_key) != 0) { finished_ = true; break; }
        if (!reverse && options && options->iterate_upper_bound &&
            Slice(top.key.data, top.key.len).compare(*options->iterate_upper_bound) >= 0) { finished_ = true; break; }
        if (reverse && options && options->iterate_lower_bound &&
            Slice(top.key.data, top.key.len).compare(*options->iterate_lower_bound) < 0) { finished_ = true; break; }
        if (!prefix.empty() && (top.key.len < prefix.size() ||
            std::memcmp(top.key.data, prefix.data(), prefix.size()) != 0)) { finished_ = true; break; }
        if (top.deferred) {
            if (!runs[top.cursor].deferred) continue;  // stale boundary marker
            resumed.clear();
            for (uint32_t i = 0; i < runs.size(); ++i) {
                RunCursor& c = runs[i];
                if (!c.deferred) continue;
                c.deferred = false;
                resumed.push_back(i);
                resume_key.assign(c.deferred_through.data,
                                  c.deferred_through.data + c.deferred_through.len);
                const size_t candidate = c.metadata->find_candidate_page(resume_key);
                c.next_page = candidate == SIZE_MAX ? 0 : candidate;
                c.seek_key = c.deferred_through;
                c.rewind_group = true;
            }
            InitialWave(false);
            for (uint32_t i : resumed) {
                RunCursor& c = runs[i];
                while (AdvanceSource(c)) {
                    // The complete inclusive covered interval came from the
                    // output. Do not reintroduce older source copies at its end.
                    if (MemSpanLess(c.deferred_through, c.key)) {
                        heap.push(HeapEntry{c.key, c.sequence, i, false});
                        break;
                    }
                }
                if (c.failed) { failed = true; break; }
            }
            continue;
        }
        const bool duplicate = top.recency >= read_before || is_duplicate(top.key) ||
            (exclusive_start && Slice(top.key.data, top.key.len).compare(Slice(StartKey(), start_len)) == 0) ||
            (reverse && options && options->iterate_upper_bound &&
             Slice(top.key.data, top.key.len).compare(*options->iterate_upper_bound) >= 0);
        if (!duplicate) {
            if (top.memtable) {
                const MemtableSlot* r = mem[top.cursor].Record();
                consume(top.key, {r->value, r->value_len()}, top.recency, r->type(), true);
            } else {
                const RunCursor& c = runs[top.cursor];
                consume(c.key, c.value, c.sequence, c.type, false);
            }
            // The caller owns a complete copy of the requested result.
            // Advancing again can refill (and fail on) a page outside the
            // requested range, so a one-shot scan stops here; a persistent
            // session advances this head at the start of its next call.
            if (!merge_status.ok() || result_full()) { advance_head_ = top; break; }
        }
        advance(top);
    }
    if (!failed && merge_status.ok() && heap.empty() && !advance_head_ && !restore_head_)
        finished_ = true;
    if (!failed && merge_status.ok() && operands) finish_merge(nullptr);
    if (persistent_ && !out.entries.empty()) {
        const ScanBuffer::Entry& last = out.entries.back();
        last_emitted_key.assign(out.bytes.data() + last.key_offset,
                                out.bytes.data() + last.key_offset + last.key_len);
        has_last_emitted = true;
    }
}

bool Database::ScanSession::Finish(std::error_code& error) {
    ScanBuffer& out = *out_;
    uint64_t pages = 0, decoded = 0, consulted = 0;
    for (const RunCursor& c : runs) {
        pages += c.pages_read;
        decoded += c.pages_decoded;
        consulted += c.pages_read != 0;
    }
    db_.scan_stat_pages_.fetch_add(pages - reported_pages, std::memory_order_relaxed);
    db_.scan_stat_pages_decoded_.fetch_add(decoded - reported_decoded, std::memory_order_relaxed);
    db_.scan_stat_page_bytes_.fetch_add((pages - reported_pages) * kPageBytes, std::memory_order_relaxed);
    db_.scan_stat_items_.fetch_add(out.entries.size(), std::memory_order_relaxed);
    db_.scan_stat_memtable_items_.fetch_add(mem_items - reported_mem_items, std::memory_order_relaxed);
    db_.scan_stat_tail_candidates_.fetch_add(tail_candidates - reported_tail_candidates,
                                             std::memory_order_relaxed);
    db_.scan_stat_disk_items_.fetch_add(disk_items - reported_disk_items, std::memory_order_relaxed);
    reported_pages = pages; reported_decoded = decoded; reported_mem_items = mem_items;
    reported_tail_candidates = tail_candidates; reported_disk_items = disk_items;
    // Configuration-sized counters, updated only on the coverage path. The
    // settled/no-redirect path adds neither an atomic update nor a clock read.
    if (deferred_runs != 0) {
        db_.scan_stat_runs_deferred_.fetch_add(deferred_runs, std::memory_order_relaxed);
        deferred_runs = 0;
    }
    if (!resumed.empty()) {
        db_.scan_stat_runs_resumed_.fetch_add(resumed.size(), std::memory_order_relaxed);
        resumed.clear();
    }

    if (!merge_status.ok()) {
        if (!resolution || !resolution->preserve_scan_prefix) out.Clear();
        if (resolution) resolution->status = merge_status;
        error = std::make_error_code(std::errc::io_error);
        return false;
    }

    if (failed || std::any_of(runs.begin(), runs.end(),
                              [](const RunCursor& c) { return c.failed; })) {
        // A leased run's pages cannot legitimately disappear; report it as an
        // I/O error rather than returning a silently truncated result.
        const RunCursor* bad = nullptr;
        for (const RunCursor& c : runs) if (c.failed) { bad = &c; break; }
        db_.LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[scan] read failure on leased run bucket="
                      << (bad ? bad->metadata->bucket_id : std::string("?"))
                      << " stage=" << (bad && bad->failure ? bad->failure : "?")
                      << " next_page=" << (bad ? bad->next_page : 0) << '\n';
        });
        db_.scan_stat_errors_.fetch_add(1, std::memory_order_relaxed);
        const bool corrupt = std::any_of(runs.begin(), runs.end(),
            [](const RunCursor& c) { return c.corrupt; });
        error = std::make_error_code(corrupt ? std::errc::illegal_byte_sequence : std::errc::io_error);
        if (corrupt && (!resolution || !resolution->preserve_scan_prefix)) out.Clear();
        return false;
    }
    db_.scan_stat_completed_runs_.fetch_add(consulted - reported_consulted, std::memory_order_relaxed);
    reported_consulted = consulted;
    db_.scan_stat_completed_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool Database::ScanSession::Fill(size_t request_limit, size_t request_bytes, ScanBuffer& out,
                                 std::error_code& error, ReadResolution* request_resolution) try {
    AXIOM_READ_STAGE_SCOPE(scan_stage, ScanLeases);
    AXIOM_READ_STAGE_SCAN_CALL(request_limit);
    error = std::error_code{};
    if (request_resolution) {
        request_resolution->status = {};
        request_resolution->sequence = kNoRecordSequence;
    }
    out.Clear();
    db_.scan_stat_scans_.fetch_add(1, std::memory_order_relaxed);
    if (request_limit == 0) return true;
    const auto caller = db_.caller_slack_.Enter();
    resolution = request_resolution;
    out_ = &out;
    limit = request_limit;
    max_bytes = request_bytes;
    if (!opened_) {
        opened_ = true;
        if (!Open(error)) return false;
    }
    AXIOM_READ_STAGE_SWITCH(scan_stage, ScanPositionAndMerge);
    Merge();
    return Finish(error);
} catch (const IoShutdownError& failure) {
    // ReadScanPages released its descriptor pins after authentic completion.
    // A persistent iterator may otherwise retain its memtable/run credits and
    // expose a prefix. Settle the whole call before notifying terminal work.
    ReleaseSets();
    ReleaseRunLeases();
    failed = true;
    finished_ = true;
    out.Clear();
    error = failure.code();
    if (request_resolution) {
        request_resolution->sequence = kNoRecordSequence;
        request_resolution->status = Status::FromError(error);
    }
    db_.scan_stat_errors_.fetch_add(1, std::memory_order_relaxed);
    db_.NotifyShutdownIoFailure();
    return false;
}

class DatabaseIterator final : public Iterator {
public:
    DatabaseIterator(Database* db, ReadOptions options, Status initial)
        : db_(db), options_(std::move(options)), initial_(std::move(initial)), status_(initial_) {
        if (!initial_.ok()) return;
        if (options_.iterate_lower_bound) {
            lower_ = options_.iterate_lower_bound->ToString();
            options_.iterate_lower_bound = Slice(lower_);
        }
        if (options_.iterate_upper_bound) {
            upper_ = options_.iterate_upper_bound->ToString();
            options_.iterate_upper_bound = Slice(upper_);
        }
    }
    void Seek(Slice target) override { SeekTarget(target, false); }
    void SeekForPrev(Slice target) override { SeekTarget(target, true); }
    void SeekToFirst() override { prefix_.clear(); StartSeek({}, false, false); }
    void SeekToLast() override { prefix_.clear(); StartSeek({}, true, true); }
    void Next() override { Step(false); }
    void Prev() override { Step(true); }
    bool Valid() const override {
        return !db_->shutdown_flag_.load(std::memory_order_acquire) &&
            status_.ok() && position_ < buffer_.entries.size();
    }
    Slice key() const override {
        return Valid() ? Slice(buffer_.Key(position_), buffer_.entries[position_].key_len) : Slice{};
    }
    Slice value() const override {
        return Valid() ? Slice(buffer_.Value(position_), buffer_.entries[position_].value_len) : Slice{};
    }
    Status status() const override {
        // Terminal notification must not erase the read failure that caused
        // this iterator to stop (including completion-integrity corruption).
        if (!status_.ok()) return status_;
        return db_->shutdown_flag_.load(std::memory_order_acquire)
            ? Status::ShutdownInProgress("database is closed") : status_;
    }
private:
    void SeekTarget(Slice target, bool reverse) {
        if (!target.valid() || target.size() > UINT32_MAX) {
            buffer_.Clear(); monotonic_walk_ = false;
            status_ = Status::InvalidArgument("invalid iterator target"); return;
        }
        const std::string owned = target.ToString();
        prefix_ = options_.prefix_same_as_start ? owned : std::string{};
        StartSeek(owned, reverse, false);
    }
    void StartSeek(Slice target, bool reverse, bool unbounded) {
        // Reused short-scan iterators reveal their demand between seeks. Use
        // that observed walk, including the positioned record, without adding
        // a resource knob. A seek-only iterator continues to request exactly
        // one record; a forward walk then continues the same session.
        seek_lookahead_ = monotonic_walk_ && seek_reverse_ == reverse
            ? steps_since_seek_ + 1 : 1;
        steps_since_seek_ = 0;
        seek_reverse_ = reverse;
        monotonic_walk_ = true;
        Refill(target, reverse, false, unbounded, seek_lookahead_);
    }
    void Step(bool reverse) {
        if (!Valid()) return;
        if (reverse != seek_reverse_) monotonic_walk_ = false;
        if (steps_since_seek_ < kSlabBytes / sizeof(Database::ScanBuffer::Entry) - 1)
            ++steps_since_seek_;
        if (reverse == reverse_) {
            if (position_ + 1 < buffer_.entries.size()) { ++position_; return; }
            if (!deferred_status_.ok()) {
                status_ = std::move(deferred_status_);
                buffer_.Clear();
                return;
            }
        } else if (position_ != 0) { --position_; return; }
        const size_t remaining = monotonic_walk_ && seek_lookahead_ > steps_since_seek_
            ? seek_lookahead_ - steps_since_seek_
            : kSlabBytes / sizeof(Database::ScanBuffer::Entry);
        const size_t limit = reverse == reverse_ ? remaining : 1;
        if (reverse == reverse_ && session_ && Continue(limit)) return;
        Refill(key(), reverse, true, false, limit);
    }
    // Continues the forward session after the last returned record. False
    // when a memtable set it borrows from has retired since its last call;
    // the caller then reopens a fresh session after key().
    bool Continue(size_t limit) {
        if (db_->shutdown_flag_.load(std::memory_order_acquire)) {
            session_.reset();
            buffer_.Clear();
            position_ = 0;
            status_ = Status::ShutdownInProgress("database is closed");
            return true;
        }
        if (session_->Finished()) {
            session_.reset();
            buffer_.Clear();
            position_ = 0;
            return true;
        }
        if (!session_->Resume()) {
            session_.reset();
            return false;
        }
        buffer_.Clear();
        if (buffer_.bytes.capacity() > 2 * kSlabBytes)
            std::vector<uint8_t>().swap(buffer_.bytes);
        position_ = 0;
        status_ = initial_;
        deferred_status_ = {};
        Fill(limit);
        return true;
    }
    void Fill(size_t limit) {
        std::error_code error;
        Database::ReadResolution resolution;
        resolution.preserve_scan_prefix = limit > 1;
        try {
            session_->Fill(limit, kSlabBytes, buffer_, error, &resolution);
            session_->Suspend();
        } catch (...) {
            session_.reset();
            throw;
        }
        Settle(error, resolution, limit);
    }
    void Settle(const std::error_code& error, Database::ReadResolution& resolution, size_t limit) {
        status_ = Status::FromError(error);
        if (!resolution.status.ok()) status_ = resolution.status;
        if (!status_.ok()) {
            session_.reset();
            if (limit > 1 && !buffer_.entries.empty()) {
                // The merge has verified these complete records. A failure
                // beyond them must not invalidate an already requested key;
                // report it only if the caller advances to that boundary.
                deferred_status_ = std::move(status_);
                status_ = {};
            } else buffer_.Clear();
        }
    }
    void Refill(Slice target, bool reverse, bool exclusive, bool unbounded, size_t limit) {
        // Copy the resume key before releasing the previous result buffer.
        const std::string resume = target.ToString();
        target = resume;
        session_.reset();
        buffer_.Clear();
        if (buffer_.bytes.capacity() > 2 * kSlabBytes)
            std::vector<uint8_t>().swap(buffer_.bytes);
        position_ = 0;
        reverse_ = reverse;
        status_ = initial_;
        deferred_status_ = {};
        if (db_->shutdown_flag_.load(std::memory_order_acquire)) {
            status_ = Status::ShutdownInProgress("database is closed");
            return;
        }
        if (!status_.ok() || options_.snapshot.read_before() == 0) return;
        if (options_.iterate_lower_bound && options_.iterate_upper_bound &&
            options_.iterate_lower_bound->compare(*options_.iterate_upper_bound) >= 0) return;
        if (!reverse && options_.iterate_lower_bound && target.compare(*options_.iterate_lower_bound) < 0) {
            target = *options_.iterate_lower_bound;
            exclusive = false;
        }
        if (reverse && options_.iterate_upper_bound &&
            (unbounded || target.compare(*options_.iterate_upper_bound) >= 0)) {
            target = *options_.iterate_upper_bound;
            exclusive = true;
            unbounded = false;
        }
        if ((!reverse && options_.iterate_upper_bound && target.compare(*options_.iterate_upper_bound) >= 0) ||
            (reverse && !unbounded && options_.iterate_lower_bound && target.compare(*options_.iterate_lower_bound) < 0)) return;
        // The retained snapshot excludes every later publication. Source leases
        // protect physical movement; unrelated commits never restart the scan.
        // At most one existing scan slab plus the final oversized record.
        if (!reverse) {
            session_ = std::make_unique<Database::ScanSession>(*db_,
                reinterpret_cast<const uint8_t*>(target.data()), target.size(),
                options_.snapshot.read_before(), &options_, prefix_, false, exclusive,
                unbounded, true);
            Fill(limit);
            return;
        }
        std::error_code error;
        Database::ReadResolution resolution;
        resolution.preserve_scan_prefix = limit > 1;
        db_->ScanOnce(reinterpret_cast<const uint8_t*>(target.data()), target.size(),
            limit, buffer_, error,
            options_.snapshot.read_before(), &options_, prefix_, kSlabBytes,
            reverse, exclusive, unbounded, &resolution);
        Settle(error, resolution, limit);
    }
    Database* db_;
    ReadOptions options_;
    std::string lower_, upper_, prefix_;
    Status initial_, status_;
    Status deferred_status_;
    Database::ScanBuffer buffer_;
    size_t position_ = 0;
    bool reverse_ = false;
    size_t seek_lookahead_ = 1;
    size_t steps_since_seek_ = 0;
    bool seek_reverse_ = false;
    bool monotonic_walk_ = false;
    // Forward walks only. It borrows options_ and prefix_, so it is declared
    // after them and destroyed before them.
    std::unique_ptr<Database::ScanSession> session_;
};

std::unique_ptr<Iterator> Database::NewIterator(const ReadOptions& options) {
    ReadOptions owned = options;
    Status status;
    const auto valid = [](Slice key) { return key.valid() && key.size() <= UINT32_MAX; };
    if ((owned.iterate_lower_bound && !valid(*owned.iterate_lower_bound)) ||
        (owned.iterate_upper_bound && !valid(*owned.iterate_upper_bound)))
        status = Status::InvalidArgument("invalid iterator bound");
    else if (owned.snapshot && !OwnsSnapshot(owned.snapshot))
        status = Status::InvalidArgument("snapshot belongs to another database");
    else {
        try { if (!owned.snapshot) owned.snapshot = GetSnapshot(); }
        catch (const std::system_error& error) { status = Status::FromError(error.code()); }
    }
    return std::make_unique<DatabaseIterator>(this, std::move(owned), std::move(status));
}

Status Database::Scan(const ReadOptions& options, Slice start, size_t limit, ScanBuffer* out) {
    if (!out) return Status::InvalidArgument("null Scan output");
    out->Clear();
    if (!start.valid() || start.size() > UINT32_MAX)
        return Status::InvalidArgument("invalid Scan start");
    ReadOptions read = options;
    const auto valid = [](Slice key) { return key.valid() && key.size() <= UINT32_MAX; };
    if ((read.iterate_lower_bound && !valid(*read.iterate_lower_bound)) ||
        (read.iterate_upper_bound && !valid(*read.iterate_upper_bound)))
        return Status::InvalidArgument("invalid Scan bound");
    if (read.snapshot && !OwnsSnapshot(read.snapshot))
        return Status::InvalidArgument("snapshot belongs to another database");
    try { if (!read.snapshot) read.snapshot = GetSnapshot(); }
    catch (const std::system_error& failure) { return Status::FromError(failure.code()); }
    if (limit == 0 || read.snapshot.read_before() == 0) return Status::OK();
    const Slice prefix = read.prefix_same_as_start ? start : Slice{};
    if (read.iterate_lower_bound && start.compare(*read.iterate_lower_bound) < 0)
        start = *read.iterate_lower_bound;
    if (read.iterate_upper_bound && start.compare(*read.iterate_upper_bound) >= 0)
        return Status::OK();
    std::error_code error;
    ReadResolution resolution;
    // A bounded Scan already knows its whole request. Preserve that limit at
    // the storage cursor instead of seeking one row then filling iterator pages.
    ScanOnce(reinterpret_cast<const uint8_t*>(start.data()), start.size(), limit,
             *out, error, read.snapshot.read_before(), &read, prefix, SIZE_MAX,
             false, false, false, &resolution);
    const auto status = resolution.status.ok() ? Status::FromError(error) : resolution.status;
    if (!status.ok()) out->Clear();
    return status;
}

Status Database::MultiGet(const ReadOptions& options, const Slice* keys, size_t count,
                          std::vector<uint8_t>* values, Status* statuses) {
    if (count != 0 && !keys) return Status::InvalidArgument("null MultiGet array");
    const MultiGetSource source{const_cast<Slice*>(keys),
        +[](void* context, size_t begin, size_t n, Slice* output) {
            std::copy_n(static_cast<const Slice*>(context) + begin, n, output);
        }};
    return MultiGet(options, count, values, statuses, source);
}

Status Database::MultiGet(const ReadOptions& options, size_t count,
                          std::vector<uint8_t>* values, Status* statuses,
                          const MultiGetSource& source) try {
    AXIOM_READ_STAGE_SCOPE(point_stage, ApiSetup);
    if (count == 0) return Status::OK();
    if (!source.prepare || !values || !statuses) return Status::InvalidArgument("null MultiGet array");
    Snapshot snapshot = options.snapshot;
    Status setup;
    if (snapshot && !OwnsSnapshot(snapshot))
        setup = Status::InvalidArgument("snapshot belongs to another database");
    else {
        try { if (!snapshot) snapshot = GetSnapshot(); }
        catch (const std::system_error& error) { setup = Status::FromError(error.code()); }
    }
    for (size_t i = 0; i < count; ++i) {
        values[i].clear();
        statuses[i] = setup.ok() ? Status::NotFound() : setup;
    }
    if (!setup.ok()) return setup;
    const uint64_t read_before = snapshot.read_before();
    // One current I/O window and at most one CPU-only lookahead window. Both
    // use the established ring window; no additional page slabs or requests.
    constexpr size_t kBatchKeys = UringRead::BatchWindow();
    struct KeyRead {
        size_t output = 0;
        bool have = false;
        uint64_t sequence = 0;
        RecordType type = RecordType::kPut;
        std::optional<uint64_t> range;
        absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 4> candidates;
        size_t next = 0;
    };
    struct SetGuard {
        absl::InlinedVector<MemtableSet*, 8> sets;
        size_t owned = 0;
        void Reset() {
            for (size_t i = 0; i < owned; ++i) sets[i]->ReleaseReader();
            owned = 0; sets.clear();
        }
        ~SetGuard() { Reset(); }
    };
    struct Window {
        std::array<KeyRead, kBatchKeys> work;
        std::array<Slice, kBatchKeys> input, keys;
        size_t begin = 0, end = 0, n = 0;
        bool ready = false;
        void Reset() {
            for (size_t i = 0; i < n; ++i) work[i] = KeyRead{};
            n = 0; ready = false;
        }
    } first;
    std::unique_ptr<Window> lookahead;
    if (count > kBatchKeys) lookahead = std::make_unique<Window>();
    auto prepare_window = [&](Window& window, size_t begin) {
        AXIOM_READ_STAGE_SCOPE(preparation_stage, MemoryLookup);
        window.begin = begin;
        window.end = begin + std::min(kBatchKeys, count - begin);
        window.ready = true; // Exceptions abort the call after its issued I/O drains.
        const size_t end = window.end;
        auto& work = window.work;
        auto& batch_keys = window.keys;
        // Preparation copies every memory value/range/sequence. No cursor
        // borrows a memtable afterwards. Release its readers here so flush
        // does not depend on completion of the current or lookahead disk I/O.
        // The call's snapshot retains history; disk candidates have separate
        // immutable physical-file leases through all their read/decode waves.
        SetGuard memory;
        auto& n = window.n;
        struct RouteScratch { std::array<std::vector<uint16_t>, kBatchKeys> routes; };
        ThreadScratch<RouteScratch> route_scratch;
        auto& routes = route_scratch->routes;
        {
            AXIOM_READ_STAGE_SCOPE(key_stage, KeyEncoding);
            source.prepare(source.context, begin, end - begin, window.input.data());
        }
        for (size_t i = begin; i < end; ++i) {
            values[i].clear();
            if (!window.input[i - begin].valid() || window.input[i - begin].size() > UINT32_MAX) {
                statuses[i] = Status::InvalidArgument("invalid MultiGet key"); continue;
            }
            statuses[i] = Status::NotFound();
            work[n].output = i;
            batch_keys[n++] = window.input[i - begin];
        }
        if (n == 0 || read_before == 0) return;
        {
            static thread_local HazardSlotDomain<MemtableSet>::Lease lease;
            auto& hazard = reader_hazards_.Acquire(lease).value;
            for (;;) {
                auto* set = active_memtable_set_.load(std::memory_order_acquire);
                if (!set) break;
                hazard.store(set, std::memory_order_release);
                if (active_memtable_set_.load(std::memory_order_acquire) == set) {
                    try { memory.sets.push_back(set); }
                    catch (...) { hazard.store(nullptr, std::memory_order_release); throw; }
                    set->AddReader();
                    ++memory.owned;
                    hazard.store(nullptr, std::memory_order_release);
                    break;
                }
                hazard.store(nullptr, std::memory_order_release);
            }
        }
        static thread_local ReadableMemoryDomain::Lease memory_lease;
        ReadableMemoryDomain::Guard readable(readable_memory_, memory_lease);
        if (readable.get()) for (auto* set : readable->sets)
            if (std::find(memory.sets.begin(), memory.sets.end(), set) == memory.sets.end())
                memory.sets.push_back(set);
        const auto include_range = [](KeyRead& key, std::optional<uint64_t> range) {
            if (range && (!key.range || *range > *key.range)) key.range = range;
        };
        std::vector<uint8_t> value;
        if (MemtableSet::KeyShardEnabled()) {
            for (size_t i = 0; i < n; ++i) {
                auto& key = work[i];
                const Slice target = batch_keys[i];
                const uint64_t hash = MemtableSet::KeyShardEnabled() ?
                    MemSpanHash{}(MemSpan{reinterpret_cast<const uint8_t*>(target.data()),
                                         static_cast<uint32_t>(target.size())}) : 0;
                const auto probe = [&](const Memtable* table) {
                    uint64_t sequence;
                    RecordType type;
                    if (table->GetAtSequence(reinterpret_cast<const uint8_t*>(target.data()),
                        target.size(), read_before - 1, value, sequence, &type) &&
                        (!key.have || sequence > key.sequence)) {
                        key.have = true; key.sequence = sequence; key.type = type;
                        values[key.output].swap(value);
                    }
                };
                for (const auto* set : memory.sets) {
                    if (!set->GetMemtables().empty())
                        include_range(key, set->GetMemtables().front()->CoveringRangeSequence(target, read_before));
                    if (MemtableSet::KeyShardEnabled()) probe(set->MemtableForHash(hash));
                    else for (const auto* table : set->GetMemtables()) probe(table);
                }
            }
        } else {
            static_assert(kBatchKeys <= Memtable::kLatestProbeBatch);
            std::array<MemSpan, kBatchKeys> probes;
            std::array<uint64_t, kBatchKeys> hashes;
            std::array<const MemtableSlot*, kBatchKeys> winners{};
            std::array<const MemtableSlot*, kBatchKeys> latest;
            for (size_t i = 0; i < n; ++i) {
                probes[i] = {reinterpret_cast<const uint8_t*>(batch_keys[i].data()),
                             static_cast<uint32_t>(batch_keys[i].size())};
                hashes[i] = MemSpanHash{}(probes[i]);
            }
            // Preserve each key's original set/shard precedence while exposing
            // independent slot and record misses across its demanded peers.
            for (const auto* set : memory.sets) {
                if (!set->GetMemtables().empty()) {
                    const auto* ranges = set->GetMemtables().front();
                    for (size_t i = 0; i < n; ++i)
                        include_range(work[i], ranges->CoveringRangeSequence(batch_keys[i], read_before));
                }
                for (const auto* table : set->GetMemtables()) {
                    if (!table->FindLatestBatch(probes.data(), hashes.data(), n, latest.data()))
                        throw std::logic_error("invalid bounded memory probe");
                    for (size_t i = 0; i < n; ++i) {
                        const auto* record = latest[i];
                        if (!record) continue;
                        auto& key = work[i];
                        const uint64_t sequence = table->Sequence(*record);
                        if (sequence >= read_before) {
                            // Keep the exact historical selector, including
                            // late older reservations and a busy/refused index.
                            uint64_t historical_sequence;
                            RecordType historical_type;
                            if (table->GetAtSequence(probes[i].data, probes[i].len,
                                read_before - 1, value, historical_sequence, &historical_type) &&
                                (!key.have || historical_sequence > key.sequence)) {
                                key.have = true; key.sequence = historical_sequence;
                                key.type = historical_type;
                                values[key.output].swap(value);
                                winners[i] = nullptr;
                            }
                        } else if (!key.have || sequence > key.sequence) {
                            key.have = true; key.sequence = sequence; key.type = record->type();
                            winners[i] = record;
                        }
                    }
                }
            }
            // Borrowed records never escape the pinned preparation scope. A
            // historical winner is already owned by the unchanged copy API.
            for (size_t i = 0; i < n; ++i) {
                if (const auto* record = winners[i])
                    values[work[i].output].assign(record->value, record->value + record->value_len());
            }
        }
        // Match scalar Get's memory-winner shortcut. Capture all memory owners
        // before loading the monotonic disk bound: a flush raises that bound
        // before removing its immutable owner under flush_queue_mutex_. A
        // winner at or above it dominates every disk point and range record.
        // Merge winners still resolve their older base in ResolveMergeRead.
        const uint64_t disk_upper_bound = published_record_max_seq_.load(std::memory_order_acquire);
        memory.Reset();
        readable.Reset();
        std::array<Slice, kBatchKeys> routed_keys;
        std::array<size_t, kBatchKeys> routed_indices;
        size_t routed_count = 0;
        for (size_t i = 0; i < n; ++i) {
            if (work[i].have && work[i].sequence >= disk_upper_bound) continue;
            routed_keys[routed_count] = batch_keys[i];
            routed_indices[routed_count++] = i;
        }
        if (routed_count != 0) {
            AXIOM_READ_STAGE_SCOPE(route_stage, RoutingAndLeases);
            static thread_local ReadMetadataDomain::Lease metadata_lease;
            ReadMetadataDomain::Guard view(read_metadata_, metadata_lease);
            if (trlmap_authoritative_ && config_.trlmap_routed_reads) {
                for (;;) {
                    trl_map_->GetBatch(routed_keys.data(), routed_count, routes.data());
                    if (view.Current()) break;
                    view.Refresh();
                }
            }
            // Every key in the batch shares one coherent metadata publication.
            // Resolution returns physical leases directly: no per-key metadata
            // mutex, scheduler mutex, allocator lookup or second map walk.
            for (size_t r = 0; r < routed_count; ++r) {
                const size_t i = routed_indices[r];
                auto& key = work[i];
                bool unresolved = false;
                absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 8> leases;
                if (trlmap_authoritative_ && config_.trlmap_routed_reads)
                    ResolveReadLeases(*view, reinterpret_cast<const uint8_t*>(batch_keys[i].data()),
                        batch_keys[i].size(), routes[r].data(), routes[r].size(), leases, unresolved);
                else {
                    for (const auto& entry : view->buckets) leases.push_back(entry.second);
                    std::sort(leases.begin(), leases.end(), [](const auto& x, const auto& y) {
                        return x->published_max_seq > y->published_max_seq;
                    });
                }
                if (unresolved) {
                    FailInvariant("multiget-unresolved-authoritative-route", &shutdown_io_);
                }
                for (const auto& entry : view->ranges)
                    include_range(key, entry.second->index().CoveringSequence(batch_keys[i], read_before));
                for (auto& lease : leases) key.candidates.push_back(std::move(lease));
            }
            // The shared view is unpinned before planning or issuing disk I/O.

        }
    };
    struct NextPreparation {
        decltype(prepare_window)* prepare;
        Window* window;
        size_t begin;
    };
    prepare_window(first, 0);
    Window* current = &first;
    Window* future = lookahead.get();
    WorkspaceLease workspace;
    ScanWorkspace& ws = *workspace;
    for (;;) {
        AXIOM_READ_STAGE_SWITCH(point_stage, PointPlanning);
        auto& work = current->work;
        auto& batch_keys = current->keys;
        const size_t n = read_before == 0 ? 0 : current->n;
        // One candidate per key per wave. Newer winners can suppress older
        // candidates before they consume any I/O. Leases span all waves.
        struct PlannedPage { size_t key; size_t page; };
        struct WaveScratch {
            std::vector<RunCursor> cursors;
            std::vector<uint8_t> seek;
            std::vector<PlannedPage> planned;
            std::vector<ScanPageRead> reads;
            std::vector<size_t> request;
        };
        ThreadScratch<WaveScratch> wave_scratch;
        auto& cursors = wave_scratch->cursors;
        auto& seek = wave_scratch->seek;
        auto& planned = wave_scratch->planned;
        auto& reads = wave_scratch->reads;
        auto& request = wave_scratch->request;
        // Cursors hold metadata leases: release them when this window ends,
        // exactly as the per-window array's destruction did; capacity stays.
        struct ClearCursors {
            std::vector<RunCursor>& c;
            ~ClearCursors() { c.clear(); }
        } clear_cursors{cursors};
        cursors.clear();
        cursors.resize(n);
        for (;;) {
            AXIOM_READ_STAGE_SWITCH(point_stage, PointPlanning);
            planned.clear(); reads.clear(); request.clear();
            for (size_t i = 0; i < n; ++i) {
                auto& key = work[i];
                if (!statuses[key.output].IsNotFound()) continue;
                while (key.next < key.candidates.size()) {
                    auto md = key.candidates[key.next++];
                    const uint64_t maximum = md->record_format == kTypedRecordFormat ?
                        md->record_max_seq : md->published_max_seq;
                    const uint64_t minimum = md->record_format == kTypedRecordFormat ?
                        md->record_base_seq : maximum;
                    if (minimum >= read_before || (key.have && maximum <= key.sequence) ||
                        (key.range && maximum < *key.range)) continue;
                    seek.clear();
                    if (!batch_keys[i].empty()) seek.assign(batch_keys[i].data(),
                        batch_keys[i].data() + batch_keys[i].size());
                    const size_t page = md->find_candidate_page(seek);
                    if (page == SIZE_MAX) continue;
                    auto& cursor = cursors[i];
                    cursor = RunCursor{};
                    cursor.metadata = std::move(md);
                    cursor.page_end = RecordPageEnd(cursor.metadata->page_format);
                    cursor.recency = cursor.metadata->published_max_seq;
                    cursor.fence_limit = cursor.metadata->fence_pages();
                    cursor.readable_limit = cursor.metadata->num_pages();
                    cursor.next_page = page;
                    cursor.seek_key = MemSpan{reinterpret_cast<const uint8_t*>(batch_keys[i].data()),
                                              static_cast<uint32_t>(batch_keys[i].size())};
                    cursor.slab[0] = ws.Slab(2 * i);
                    cursor.slab[1] = ws.Slab(2 * i + 1);
                    if (!cursor.slab[0] || !cursor.slab[1]) {
                        statuses[key.output] = Status::IOError("MultiGet page allocation failed"); break;
                    }
                    planned.push_back({i, page});
                    break;
                }
            }
            if (planned.empty()) break;
            std::sort(planned.begin(), planned.end(), [&](const auto& a, const auto& b) {
                const auto& ma = *cursors[a.key].metadata;
                const auto& mb = *cursors[b.key].metadata;
                return ma.fd_cache_incarnation != mb.fd_cache_incarnation ?
                    ma.fd_cache_incarnation < mb.fd_cache_incarnation : a.page < b.page;
            });
            for (const auto& page : planned) {
                auto& cursor = cursors[page.key];
                if (reads.empty() || reads.back().metadata != cursor.metadata.get() ||
                    reads.back().first_page != page.page) {
                    ScanPageRead read;
                    read.metadata = cursor.metadata.get(); read.first_page = page.page;
                    read.pages = 1; read.buf = cursor.slab[0];
                    reads.push_back(read);
                }
                request.push_back(reads.size() - 1);
            }
            if (future && !future->ready) {
                const auto run = +[](void* opaque) {
                    auto& work = *static_cast<NextPreparation*>(opaque);
                    (*work.prepare)(*work.window, work.begin);
                };
                NextPreparation preparation{&prepare_window, future, current->end};
                ReadScanPages(reads.data(), reads.size(), run, &preparation);
            } else ReadScanPages(reads.data(), reads.size());
            AXIOM_READ_STAGE_SWITCH(point_stage, PointDecode);
            for (size_t p = 0; p < planned.size(); ++p) {
                const auto page = planned[p];
                auto& cursor = cursors[page.key];
                const auto& read = reads[request[p]];
                if (read.result != static_cast<ssize_t>(kPageBytes)) {
                    cursor.corrupt = read.corrupt;
                    cursor.Fail("MultiGet first wave"); continue;
                }
                if (read.buf != cursor.slab[0]) std::memcpy(cursor.slab[0], read.buf, kPageBytes);
                cursor.slab_first[0] = page.page; cursor.slab_pages[0] = 1;
            }
            auto refill = [&](RunCursor& cursor, size_t page) {
                cursor.PreserveInPageFields();
                const int slab = cursor.active ^ 1;
                ScanPageRead read;
                read.metadata = cursor.metadata.get(); read.first_page = page;
                read.pages = 1; read.buf = cursor.slab[slab];
                ReadScanPages(&read, 1);
                if (read.result != static_cast<ssize_t>(kPageBytes)) {
                    cursor.corrupt = read.corrupt;
                    cursor.Fail("MultiGet continuation"); return false;
                }
                cursor.slab_first[slab] = page; cursor.slab_pages[slab] = 1;
                return true;
            };
            for (const auto& page : planned) {
                auto& cursor = cursors[page.key];
                auto& key = work[page.key];
                const Slice target = batch_keys[page.key];
                bool following = false;
                while (!cursor.failed && AdvanceRun(cursor, refill, ws, false, &target, read_before)) {
                    const int cmp = Slice(cursor.key.data, cursor.key.len).compare(target);
                    if (cmp == 0) {
                        following = true;
                        if (cursor.sequence < read_before) {
                            if (!key.have || cursor.sequence > key.sequence) {
                                key.have = true; key.sequence = cursor.sequence; key.type = cursor.type;
                                values[key.output].assign(cursor.value.data, cursor.value.data + cursor.value.len);
                            }
                            break;
                        }
                    }
                    if (!following && (cursor.cur_page != cursor.record_page ||
                        cursor.offset == cursor.page_end || cursor.page[cursor.offset] == 0)) break;
                }
                if (cursor.failed) statuses[key.output] = cursor.corrupt
                    ? Status::Corruption("MultiGet malformed record or page checksum mismatch")
                    : Status::IOError("MultiGet leased page read failed");
            }
        }
        for (size_t i = 0; i < n; ++i) {
            const auto& key = work[i];
#if AXIOM_MERGE_LOCALIZE_VERIFY
            if (statuses[key.output].IsNotFound()) {
                const bool visible = key.have && !IsDeletion(key.type) &&
                    (!key.range || key.sequence >= *key.range);
                const uint64_t sequence = key.range && (!key.have || *key.range > key.sequence)
                    ? *key.range : key.have ? key.sequence : kNoRecordSequence;
                VerifyLocalizedRead(reinterpret_cast<const uint8_t*>(batch_keys[i].data()),
                    batch_keys[i].size(), read_before, 0, visible, sequence, key.type,
                    values[key.output], true);
            }
#endif
            if (statuses[key.output].IsNotFound() && key.have && !IsDeletion(key.type) &&
                (!key.range || key.sequence >= *key.range)) {
                statuses[key.output] = Status::OK();
                if (key.type == RecordType::kMerge) {
                    uint64_t sequence;
                    statuses[key.output] = ResolveMergeRead(read_before, batch_keys[i],
                        &values[key.output], &sequence);
                }
            }
            else values[key.output].clear();
        }
        {
            AXIOM_READ_STAGE_SCOPE(finish_stage, ValueValidation);
            if (source.finish) source.finish(source.context, current->begin, current->end - current->begin);
        }
        if (!future) break;
        if (!future->ready) prepare_window(*future, current->end);
        current->Reset();
        std::swap(current, future);
        if (current->end == count) future = nullptr;
    }
    return Status::OK();
} catch (const IoShutdownError& error) {
    // ReadScanPages drains accepted requests and releases descriptor pins
    // before rethrowing lookahead preparation failures. Both windows and
    // their memory/metadata/cursor leases have now unwound as well.
    NotifyShutdownIoFailure();
    const auto failure = Status::FromError(error.code());
    for (size_t i = 0; i < count; ++i) {
        values[i].clear();
        statuses[i] = failure;
    }
    return failure;
}

Status Database::ResolveMergeRead(uint64_t read_before, Slice key,
                                  std::vector<uint8_t>* value, uint64_t* sequence) {
    value->clear(); *sequence = kNoRecordSequence;
    ReadResolution resolution; resolution.exact_key = &key;
    ScanBuffer output;
    std::error_code error;
    try {
        ScanOnce(reinterpret_cast<const uint8_t*>(key.data()), key.size(), 1, output, error,
                 read_before, nullptr, {}, SIZE_MAX, false, false, false, &resolution);
        if (!resolution.status.ok()) return resolution.status;
        if (error) return Status::FromError(error);
        *sequence = resolution.sequence;
        if (output.entries.empty()) return Status::NotFound();
        value->assign(output.Value(0), output.Value(0) + output.entries[0].value_len);
        return Status::OK();
    } catch (const std::bad_alloc&) { return Status::Busy("merge read workspace allocation failed"); }
}

bool Database::ScanOnce(const uint8_t* start_key, size_t start_len, size_t limit,
                        ScanBuffer& out, std::error_code& error, uint64_t read_before,
                        const ReadOptions* options, Slice prefix, size_t max_bytes,
                        bool reverse, bool exclusive_start, bool unbounded_start, ReadResolution* resolution) {
    ScanSession session(*this, start_key, start_len, read_before, options, prefix, reverse,
                        exclusive_start, unbounded_start, false);
    return session.Fill(limit, max_bytes, out, error, resolution);
}

}  // namespace axiom
