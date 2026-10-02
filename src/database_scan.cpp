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
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"
#include "uring_read.h"

#include <algorithm>
#include <chrono>
#include <cstring>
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
// Disk recency for a run whose sequence range is not yet registered (an
// early-registered compaction output). Newer than every registered run, older
// than every memtable record, matching Get's "pending output first" rule.
constexpr uint64_t kPendingOutputRecency = kMemtableRecencyBit - 1;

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

ScanWorkspace& Workspace() {
    static thread_local ScanWorkspace ws;
    return ws;
}

// One published run.
struct RunCursor {
    std::shared_ptr<const BucketMetadata> metadata;
    uint16_t bucket = 0;
    uint64_t recency = 0;
    double share = 0.0;          // fraction of resident pages held by this run
    // An exact durable output covers this source through this inclusive key.
    // The span belongs to an output metadata image leased in the same runs
    // snapshot, not to the mutable redirect map. No per-key state is added.
    MemSpan deferred_through{};
    bool deferred = false;
    bool initial_read_done = false;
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
    size_t fence_limit = 0;      // exclusive: pages where a record may begin
    size_t readable_limit = 0;   // exclusive: pages a record may continue into
    size_t offset = kPageBytes;  // parse offset; >= kPageBytes loads a page
    uint32_t page_records = 0;   // records decoded on the current entry page
    bool exhausted = false;
    bool failed = false;
    bool entry_page_published = false;
    const char* failure = nullptr;
    MemSpan key{};
    MemSpan value{};
    uint64_t pages_read = 0;
    uint64_t pages_decoded = 0;   // entry and continuation pages the decoder consumed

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
    if (!EnsurePage(c, read, c.next_page)) {
        if (!c.failed) c.Fail("entry-page-read");
        return false;
    }
    ++c.pages_decoded;
    ++c.next_page;
    const uint16_t start =
        static_cast<uint16_t>(static_cast<uint16_t>(c.page[0]) << 8 | c.page[1]);
    if (start < 2 || start >= kPageBytes) {
        c.Fail("entry-page-header");
        return false;
    }
    c.offset = start;
    c.entry_page_published = true;
    return true;
}

template <class Reader>
bool LoadContinuationPage(RunCursor& c, Reader& read) {
    if (c.next_page >= c.readable_limit) {
        c.Fail("continuation-eof");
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
template <class Reader>
bool ReadVarint(RunCursor& c, Reader& read, uint32_t& out) {
    uint32_t v = 0;
    for (;;) {
        if (c.offset >= kPageBytes && !LoadContinuationPage(c, read)) return false;
        const uint8_t b = c.page[c.offset++];
        v = (v << 7) | (b & 0x7Fu);
        if ((b & 0x80u) == 0) break;
    }
    out = v;
    return true;
}

// Bytes of a key or value. In place when the field sits inside the current
// page (always true under align_small_records); otherwise gathered into the
// cursor's scratch across continuation pages.
template <class Reader>
bool ReadBytes(RunCursor& c, Reader& read, uint32_t n, RunCursor::FieldRef& f) {
    f.len = n;
    if (c.offset + n <= kPageBytes) {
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
        if (c.offset >= kPageBytes && !LoadContinuationPage(c, read)) return false;
        const uint32_t take = static_cast<uint32_t>(
            std::min<size_t>(n - done, kPageBytes - c.offset));
        c.scratch.insert(c.scratch.end(), c.page + c.offset,
                         c.page + c.offset + take);
        c.offset += take;
        done += take;
    }
    return true;
}

// Advances to the next record. false when exhausted or failed.
template <class Reader>
bool AdvanceRun(RunCursor& c, Reader& read, ScanWorkspace& ws) {
    for (;;) {
        if (c.exhausted) return false;
        if (c.offset >= kPageBytes && !LoadEntryPage(c, read, ws)) return false;
        c.scratch.clear();
        c.key_ref = RunCursor::FieldRef{};
        c.value_ref = RunCursor::FieldRef{};
        uint32_t key_len = 0;
        if (!ReadVarint(c, read, key_len)) return false;
        if (key_len == 0) {
            // Padding sentinel: no further record begins on this page.
            c.offset = kPageBytes;
            continue;
        }
        if (!ReadBytes(c, read, key_len, c.key_ref)) return false;
        uint32_t value_len = 0;
        if (!ReadVarint(c, read, value_len)) return false;
        if (!ReadBytes(c, read, value_len, c.value_ref)) return false;
        c.key = c.Resolve(c.key_ref);
        c.value = c.Resolve(c.value_ref);
        ++c.page_records;
        if (!c.entry_page_published) c.offset = kPageBytes;
        return true;
    }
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
    const MemtableSlot* Record() const {
        if (merged) {
            const MemtableSet::MergedEntry& e = merged[pos];
            return (*shards)[e.shard]->RecordAtIndex(static_cast<size_t>(e.id) - 1);
        }
        return memtable->RecordAtIndex(static_cast<size_t>(entries[pos].id) - 1);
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
    bool operator()(const HeapEntry& a, const HeapEntry& b) const {
        if (MemSpanLess(b.key, a.key)) return true;
        if (MemSpanLess(a.key, b.key)) return false;
        // Coverage is inclusive. Emit real records at the boundary before
        // activating a source that can contribute only strictly after it.
        if (a.deferred != b.deferred) return a.deferred;
        return a.recency < b.recency;
    }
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
    s.memtable_index_builds = scan_stat_index_builds_.load(std::memory_order_relaxed);
    s.waves = scan_stat_waves_.load(std::memory_order_relaxed);
    s.pages_decoded = scan_stat_pages_decoded_.load(std::memory_order_relaxed);
    s.errors = scan_stat_errors_.load(std::memory_order_relaxed);
    s.cache_pages = scan_stat_cache_pages_.load(std::memory_order_relaxed);
    if (compaction_executor_ && compaction_executor_->route_pipeline()) {
        const auto& admission = compaction_executor_->route_pipeline()->scan_admission();
        if (admission.enabled()) {
            const auto a = admission.GetStats();
            s.admission_rate = a.rate_requests_per_sec;
            s.admission_requests = a.limited_requests;
            s.admission_wait_ns = a.reserved_wait_ns;
            s.admission_up = a.rate_increases;
            s.admission_down = a.rate_decreases;
        }
    }
    return s;
}

void Database::ReadScanPages(ScanPageRead* reads, size_t n) {
    if (n == 0) return;
    struct Pin {
        FdCache::Key key;
        FdCache::Ent* ent = nullptr;
    };
    absl::InlinedVector<Pin, 16> pins(n);
    absl::InlinedVector<UringRead::Request, 16> reqs(n);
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
        pins[i].key = FdCache::Key{md.fd_cache_incarnation, fd_sst_id};
        pins[i].ent = fd_cache_.Acquire(
            pins[i].key, md.bucket_number,
            md.get_sstable_path(r.first_page, config_.data_directory).c_str());
        reqs[i].fd = pins[i].ent ? pins[i].ent->fd : -1;
        reqs[i].buf = r.buf;
        reqs[i].len = r.pages * kPageBytes;
        reqs[i].off = static_cast<off_t>(
            md.get_page_offset_in_sstable(r.first_page) * kPageBytes);
        reqs[i].result = -1;
        r.result = -1;
        // Page cache: serve the leading resident pages of the group from
        // memory and read only the missing suffix. A group's page count varies
        // with the scan length (uniform 1..100), so the same hot start key asks
        // for 2 pages one time and 3 the next; all-or-nothing matching measured
        // ~5% device-read savings at 1B where prefix matching is expected to
        // give the zipfian hot set (2026-09-05).
        if (page_cache_ && pins[i].ent) {
            const uint64_t off0 = md.get_page_offset_in_sstable(r.first_page);
            size_t hit = 0;
            for (; hit < r.pages; ++hit) {
                const PageCache::Key k{md.fd_cache_incarnation, fd_sst_id, off0 + hit};
                if (!page_cache_->Lookup(k, r.buf + hit * kPageBytes)) break;
            }
            if (hit > 0) scan_stat_cache_pages_.fetch_add(hit, std::memory_order_relaxed);
            if (hit == r.pages) {
                reqs[i].result = static_cast<ssize_t>(r.pages * kPageBytes);
                reqs[i].fd = -1;   // nothing to issue for this group
            } else if (hit > 0) {
                prefix[i] = hit;
                reqs[i].buf = r.buf + hit * kPageBytes;
                reqs[i].off += static_cast<off_t>(hit * kPageBytes);
                reqs[i].len = (r.pages - hit) * kPageBytes;
            }
        }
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
    absl::InlinedVector<UringRead::Request, 16> issue;
    absl::InlinedVector<size_t, 16> issue_index;
    size_t wave_bytes = 0;
    for (size_t i = 0; i < n; ++i) {
        if (reqs[i].fd < 0) continue;
        issue.push_back(reqs[i]);
        issue_index.push_back(i);
        wave_bytes += reqs[i].len;
    }
    if (!issue.empty()) {
        // Reserve one virtual-time slot for this actual cache-miss wave.
        // Snapshot locks are already released; no mutex is held while waiting.
        // Admission selected useful coalescing from the whole topology; its
        // execution still needs read/write balance. Unrestricted scan waves
        // can starve real device writes for seconds, leaving an admitted fold
        // unable to remove the fan-out that is causing the scan pressure.
        // Reuse the existing adaptive write-service feedback for BOTH required
        // and selected optional work. Point reads never enter this gate.
        if (compaction_executor_ && compaction_executor_->route_pipeline()) {
            auto& admission = compaction_executor_->route_pipeline()->scan_admission();
            if (admission.enabled()) {
                const uint64_t now_ns = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
                const uint64_t delay = admission.ReserveReadDelayNs(
                    static_cast<uint32_t>(issue.size()),
                    in_flight_compactions_.load(std::memory_order_relaxed) != 0,
                    now_ns);
                if (delay != 0)
                    std::this_thread::sleep_for(std::chrono::nanoseconds(delay));
            }
        }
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
            if (IoScheduler::Instance().mode() == IoScheduler::Mode::kLatency)
                return true;
            const char* e = std::getenv("AXIOM_SCAN_IO_SCHED");
            return e && e[0] == '1';
        }();
        ssize_t moved = 0;
        if (scheduled) {
            IoScope io(IoAccount::kScanRead, wave_bytes,
                       static_cast<uint32_t>(issue.size()));
            UringRead::PreadBatch(issue.data(), issue.size());
            for (size_t k = 0; k < issue.size(); ++k) {
                reqs[issue_index[k]].result = issue[k].result;
                if (issue[k].result > 0) moved += issue[k].result;
            }
            io.Settle(moved);
        } else {
#if AXIOM_INSTRUMENT
            IoAccount::Counters& k = IoAccount::Instance()[IoAccount::kScanRead];
            k.inflight.fetch_add(1, std::memory_order_relaxed);
            const auto t0 = std::chrono::steady_clock::now();
#endif
            UringRead::PreadBatch(issue.data(), issue.size());
            for (size_t k2 = 0; k2 < issue.size(); ++k2) {
                reqs[issue_index[k2]].result = issue[k2].result;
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
        // One update per issued wave, excluding cache bytes and independent
        // of diagnostic builds. Never subtract counters updated at different
        // operation boundaries to manufacture physical read traffic.
        if (moved > 0)
            scan_stat_device_bytes_.fetch_add(static_cast<uint64_t>(moved),
                                             std::memory_order_relaxed);
    }
    scan_stat_waves_.fetch_add(1, std::memory_order_relaxed);
    for (size_t i = 0; i < n; ++i) {
        ScanPageRead& r = reads[i];
        r.result = reqs[i].result;
        if (pins[i].ent) {
            const bool issued = reqs[i].fd >= 0;
            fd_cache_.Release(pins[i].key, pins[i].ent);
            if (issued && r.result < 0) fd_cache_.DropBucket(r.metadata->bucket_number);
            // Populate the cache with pages the device just returned (full
            // cache hits set fd = -1 and are skipped here; a partial hit
            // inserts only the suffix that was read).
            if (page_cache_ && issued && r.result > 0) {
                const BucketMetadata& md = *r.metadata;
                const uint64_t off0 =
                    md.get_page_offset_in_sstable(r.first_page) + prefix[i];
                const size_t got = static_cast<size_t>(r.result) / kPageBytes;
                for (size_t p = 0; p < got; ++p) {
                    const PageCache::Key k{md.fd_cache_incarnation, pins[i].key.sstable_id, off0 + p};
                    page_cache_->Insert(k, r.buf + (prefix[i] + p) * kPageBytes);
                }
            }
            // A cached prefix is valid data whether or not the suffix read
            // succeeded: report prefix + suffix pages.
            if (prefix[i] > 0) {
                const ssize_t suffix = r.result > 0 ? r.result : 0;
                r.result = static_cast<ssize_t>(prefix[i] * kPageBytes) + suffix;
            }
        }
        if (r.result > 0) {
            stat_scan_page_reads_.fetch_add(
                static_cast<uint64_t>(r.result) / kPageBytes,
                std::memory_order_relaxed);
        }
    }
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
    error = std::error_code{};
    out.Clear();
    scan_stat_scans_.fetch_add(1, std::memory_order_relaxed);
    if (limit == 0) return true;
    const auto caller = caller_slack_.Enter();
    const MemSpan start{start_key, static_cast<uint32_t>(start_len)};
    ScanWorkspace& ws = Workspace();

    // ── 1. Memtable sets: register as a reader, exactly as Get does. ──
    struct SetReaderGuard {
        absl::InlinedVector<MemtableSet*, 8> sets;
        ~SetReaderGuard() { for (MemtableSet* s : sets) s->ReleaseReader(); }
    } reader_guard;
    {
        static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
        auto& reader_slot = reader_hazards_.Acquire(reader_lease);
        std::atomic<MemtableSet*>& my_rhazard = reader_slot.value;
        for (;;) {
            MemtableSet* p = active_memtable_set_.load(std::memory_order_acquire);
            if (p == nullptr) break;
            my_rhazard.store(p, std::memory_order_release);
            if (active_memtable_set_.load(std::memory_order_acquire) == p) {
                p->AddReader();
                my_rhazard.store(nullptr, std::memory_order_release);
                reader_guard.sets.push_back(p);
                break;
            }
            my_rhazard.store(nullptr, std::memory_order_release);
        }
    }
    {
        std::lock_guard<std::mutex> lock(flush_queue_mutex_);
        for (auto it = flush_queue_.rbegin(); it != flush_queue_.rend(); ++it) {
            it->first->AddReader();
            reader_guard.sets.push_back(it->first);
        }
        for (auto it = flushing_sets_.rbegin(); it != flushing_sets_.rend(); ++it) {
            (*it)->AddReader();
            reader_guard.sets.push_back(*it);
        }
    }

    // ── 2. Published runs: lease every one under the metadata lock. ──
    static const bool defer_covered = [] {
        const char* e = std::getenv("AXIOM_SCAN_DEFER_COVERED");
        return e == nullptr || e[0] != '0';
    }();
    std::vector<RunCursor> runs;
    uint64_t deferred_runs = 0;
    {
        std::shared_lock<std::shared_mutex> route_lifetime(
            routed_resolver_lifetime_mutex_);
        std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
        // Resolve only exact source->output relationships, never infer
        // coverage from recency or from an unsuccessful fence lookup. Require
        // the output to be in this same immutable, physically leased snapshot.
        const auto covered_through = [&](uint16_t source, uint16_t output,
                                         const BucketMetadataRanges& ranges) {
            MemSpan result{};
            const auto target = bucket_metadata_.find(output);
            if (source == output || target == bucket_metadata_.end()) return result;
            // Keep the covering output active. Chained transitions take the
            // ordinary read path instead of depending on another deferred run.
            if (bucket_route_range_redirects_.contains(output) ||
                bucket_scan_range_redirects_.contains(output) ||
                (bottom_transition_.active &&
                 bottom_transition_.old_bucket == output)) return result;
            for (const auto& range : ranges) {
                const MemSpan first{range.first.data(),
                                    static_cast<uint32_t>(range.first.size())};
                const MemSpan last{range.second.data(),
                                   static_cast<uint32_t>(range.second.size())};
                if (MemSpanLess(start, first) || MemSpanLess(last, start)) continue;
                for (const auto& published : target->second->published_key_ranges) {
                    const MemSpan output_first{
                        published.first.data(),
                        static_cast<uint32_t>(published.first.size())};
                    const MemSpan output_last{
                        published.second.data(),
                        static_cast<uint32_t>(published.second.size())};
                    if (MemSpanLess(start, output_first) ||
                        MemSpanLess(output_last, start) ||
                        MemSpanLess(last, output_last)) continue;
                    // This bound is no wider than the source's redirect and
                    // points into the shared output image, which survives map
                    // replacement and source retirement until Scan returns.
                    return output_last;
                }
            }
            return result;
        };
        runs.reserve(bucket_metadata_.size());
        for (const auto& [bucket, md] : bucket_metadata_) {
            RunCursor c;
            c.metadata = md;
            c.bucket = bucket;
            if (defer_covered) {
                const auto redirect = bucket_route_range_redirects_.find(bucket);
                if (redirect != bucket_route_range_redirects_.end()) {
                    c.deferred_through = covered_through(
                        bucket, redirect->second.output, redirect->second.ranges);
                } else if (const auto scan_redirect =
                               bucket_scan_range_redirects_.find(bucket);
                           scan_redirect != bucket_scan_range_redirects_.end()) {
                    const auto target = bucket_metadata_.find(scan_redirect->second);
                    if (target != bucket_metadata_.end())
                        c.deferred_through = covered_through(
                            bucket, scan_redirect->second,
                            target->second->published_key_ranges);
                } else if (bottom_transition_.active &&
                           bottom_transition_.old_bucket == bucket) {
                    c.deferred_through = covered_through(
                        bucket, bottom_transition_.new_bucket,
                        bottom_transition_.ranges);
                }
                c.deferred = c.deferred_through.data != nullptr;
                deferred_runs += c.deferred;
            }
            bucket_reader_refs_[bucket].fetch_add(1, std::memory_order_acq_rel);
            runs.push_back(std::move(c));
        }
    }
    struct LeaseGuard {
        Database* db;
        std::vector<RunCursor>& runs;
        ~LeaseGuard() {
            for (RunCursor& c : runs) {
                if (db->bucket_reader_refs_[c.bucket].fetch_sub(
                        1, std::memory_order_acq_rel) == 1)
                    db->reader_quiesce_cv_.notify_all();
            }
        }
    } lease_guard{this, runs};
    // A partial output inherits its source sequence frontier. It supersedes
    // those sources, not an unrelated newer flush. Read this from the same
    // immutable metadata image as its fences; terminal markers take over once
    // the output is fully committed.
    for (RunCursor& c : runs) {
        if (c.metadata->pending_compaction_max_seq) {
            c.recency = *c.metadata->pending_compaction_max_seq;
            continue;
        }
        auto range = bucket_id_allocator_
            ? bucket_id_allocator_->GetRunSeqRange(c.bucket)
            : std::nullopt;
        c.recency = range ? range->second : kPendingOutputRecency;
    }

    // ── 3. Position every run cursor from its fences (no I/O yet). ──
    std::vector<uint8_t> start_vec(start_key, start_key + start_len);
    size_t total_pages = 0;
    for (RunCursor& c : runs) total_pages += c.metadata->num_pages();
    for (size_t i = 0; i < runs.size(); ++i) {
        RunCursor& c = runs[i];
        c.slab[0] = ws.Slab(2 * i);
        c.slab[1] = ws.Slab(2 * i + 1);
        if (c.slab[0] == nullptr || c.slab[1] == nullptr) {
            error = std::make_error_code(std::errc::not_enough_memory);
            scan_stat_errors_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const BucketMetadata& md = *c.metadata;
        c.fence_limit = md.fence_pages();
        c.readable_limit = md.num_pages();
        c.share = total_pages ? static_cast<double>(md.num_pages()) / total_pages : 0.0;
        if (c.deferred) continue;
        size_t candidate = start_len == 0 ? SIZE_MAX : md.find_candidate_page(start_vec);
        // SIZE_MAX: the start key precedes the run's first key (or the run is
        // empty), so the cursor begins at the first page that holds a record.
        c.next_page = candidate == SIZE_MAX ? 0 : candidate;
        c.offset = kPageBytes;
    }
    scan_stat_runs_.fetch_add(runs.size(), std::memory_order_relaxed);

    // Page-group size for a run: one page plus the run's expected share of the
    // records still wanted. Sizes a read only; never a correctness input.
    auto pages_for = [&](const RunCursor& c, size_t first) -> size_t {
        const size_t remaining =
            limit > out.entries.size() ? limit - out.entries.size() : 1;
        const double expected = remaining * c.share / std::max(1.0, ws.records_per_page);
        size_t k = 1 + static_cast<size_t>(expected + 0.5);
        k = std::min(k, kMaxPagesPerRead);
        // Never cross an SST file or the run's readable extent.
        const size_t in_sst = BucketMetadata::PAGES_PER_SSTABLE -
                              (first % BucketMetadata::PAGES_PER_SSTABLE);
        k = std::min(k, in_sst);
        if (first + k > c.readable_limit) k = c.readable_limit - first;
        return std::max<size_t>(k, 1);
    };
    // Issue one wave: the primary cursor's group at `first` into its standby
    // slab, plus a standby prefetch for every other live cursor already on
    // the last page of its buffer.
    absl::InlinedVector<ScanPageRead, 16> wave;
    absl::InlinedVector<std::pair<uint32_t, int>, 16> wave_targets;  // (cursor, slab)
    auto issue_wave = [&](RunCursor* primary, size_t first) -> bool {
        wave.clear();
        wave_targets.clear();
        for (uint32_t i = 0; i < runs.size(); ++i) {
            RunCursor& c = runs[i];
            size_t page_first = 0;
            if (&c == primary) {
                page_first = first;
            } else {
                if (!c.AtBufferEnd() || c.cur_page == SIZE_MAX) continue;
                // Prefetch only when this run is likely to need another page
                // before the scan reaches its limit: its expected remaining
                // contribution (share of the records still wanted) must be at
                // least half a page. Unconditional prefetch read pages that
                // the merge never consumed (measured 10.75 pages per scan
                // against a floor near 8).
                {
                    const size_t remaining =
                        limit > out.entries.size() ? limit - out.entries.size() : 0;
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
            r.pages = pages_for(c, page_first);
            r.buf = c.slab[target];
            wave.push_back(r);
            wave_targets.push_back({i, target});
        }
        ReadScanPages(wave.data(), wave.size());
        bool primary_ok = primary == nullptr;
        for (size_t k = 0; k < wave.size(); ++k) {
            RunCursor& c = runs[wave_targets[k].first];
            const int target = wave_targets[k].second;
            const ScanPageRead& r = wave[k];
            const size_t got = r.result > 0
                ? static_cast<size_t>(r.result) / kPageBytes : 0;
            if (got == 0) {
                if (&c == primary) c.Fail("wave-read");
                c.slab_pages[target] = 0;
                continue;
            }
            c.slab_first[target] = r.first_page;
            c.slab_pages[target] = got;
            c.pages_read += got;
            if (&c == primary) primary_ok = true;
        }
        return primary_ok;
    };
    auto read_into = [&](RunCursor& c, size_t first) -> bool {
        return issue_wave(&c, first);
    };

    // ── 4. Memtable cursors over the ordered views. ──
    std::vector<std::shared_ptr<const Memtable::OrderIndexState>> keep_states;
    std::vector<std::shared_ptr<const MemtableSet::MergedOrderIndex>> keep_merged;
    std::vector<MemCursor> mem;
    uint64_t tail_records = 0;
    const uint64_t builds_before = Memtable::OrderIndexBuilds();
    size_t tail_slot = 0;
    const uint64_t start_prefix = Memtable::KeyPrefix(start_key, static_cast<uint32_t>(start_len));
    for (MemtableSet* set : reader_guard.sets) {
        // Immutable sets: one merged cursor for the whole set when available.
        if (auto merged = set->MergedOrder()) {
            const std::vector<Memtable*>& shards = set->GetMemtables();
            const MemtableSet::MergedEntry* lo = merged->entries.data();
            const MemtableSet::MergedEntry* hi = lo + merged->entries.size();
            if (start_len != 0) {
                lo = std::lower_bound(
                    lo, hi, start,
                    [&shards, start_prefix](const MemtableSet::MergedEntry& e,
                                            const MemSpan& s) {
                        if (e.prefix != start_prefix) return e.prefix < start_prefix;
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
                mem.push_back(c);
            }
            keep_merged.push_back(std::move(merged));
            continue;
        }
        for (Memtable* mt : set->GetMemtables()) {
            const size_t published = mt->PublishedRecordCount();
            if (published == 0) continue;
            std::shared_ptr<const Memtable::OrderIndexState> state =
                mt->OrderIndex(published);
            size_t indexed = 0;
            if (state) {
                indexed = state->indexed_records;
                for (const Memtable::OrderRun& run : state->runs) {
                    const Memtable::OrderEntry* lo = run.entries.get();
                    const Memtable::OrderEntry* hi = lo + run.count;
                    if (start_len != 0) {
                        lo = std::lower_bound(
                            lo, hi, start,
                            [mt, start_prefix](const Memtable::OrderEntry& e,
                                               const MemSpan& s) {
                                return mt->EntryKeyBelow(e, start_prefix, s);
                            });
                    }
                    if (lo == hi) continue;
                    MemCursor c;
                    c.memtable = mt;
                    c.entries = lo;
                    c.count = static_cast<uint32_t>(hi - lo);
                    c.pos = 0;
                    mem.push_back(c);
                }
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
                std::vector<Memtable::OrderEntry>& tail = ws.Tail(tail_slot++);
                const auto less = [mt](const Memtable::OrderEntry& a,
                                       const Memtable::OrderEntry& b) {
                    return mt->EntryLess(a, b);
                };
                for (size_t idx = indexed; idx < published; ++idx) {
                    const Memtable::OrderEntry e = mt->EntryFor(idx);
                    if (start_len != 0 && mt->EntryKeyBelow(e, start_prefix, start))
                        continue;
                    if (tail.size() < limit) {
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
                    MemCursor c;
                    c.memtable = mt;
                    c.entries = tail.data();
                    c.count = static_cast<uint32_t>(tail.size());
                    c.pos = 0;
                    mem.push_back(c);
                }
            }
        }
    }
    scan_stat_memtable_cursors_.fetch_add(mem.size(), std::memory_order_relaxed);
    scan_stat_tail_records_.fetch_add(tail_records, std::memory_order_relaxed);
    scan_stat_index_builds_.fetch_add(Memtable::OrderIndexBuilds() - builds_before,
                                      std::memory_order_relaxed);

    // ── 5. Prime active runs together; covered sources stay I/O-free. ──
    // Reused at the first coverage boundary to activate ALL deferred sources
    // in one batch, rather than serializing a separate round trip per source.
    const auto initial_wave = [&] {
        wave.clear();
        wave_targets.clear();
        for (uint32_t i = 0; i < runs.size(); ++i) {
            RunCursor& c = runs[i];
            if (c.deferred || c.initial_read_done) continue;
            c.initial_read_done = true;
            // Start at the first page that can begin a record at or after the
            // candidate, so the wave reads useful pages.
            if (!SeekEntryPage(c)) continue;
            const size_t p = c.next_page;
            ScanPageRead r;
            r.metadata = c.metadata.get();
            r.first_page = p;
            r.pages = pages_for(c, p);
            r.buf = c.slab[1];
            wave.push_back(r);
            wave_targets.push_back({i, 1});
        }
        ReadScanPages(wave.data(), wave.size());
        for (size_t k = 0; k < wave.size(); ++k) {
            RunCursor& c = runs[wave_targets[k].first];
            const ScanPageRead& r = wave[k];
            const size_t got = r.result > 0
                ? static_cast<size_t>(r.result) / kPageBytes : 0;
            if (got == 0) { c.Fail("first-wave-read"); continue; }
            c.slab_first[1] = r.first_page;
            c.slab_pages[1] = got;
            c.pages_read += got;
        }
    };
    initial_wave();

    // ── 6. Prime the heap: first record >= start from every cursor. ──
    std::priority_queue<HeapEntry, std::vector<HeapEntry>, HeapLater> heap;
    for (uint32_t i = 0; i < mem.size(); ++i) {
        const MemtableSlot* r = mem[i].Record();
        heap.push(HeapEntry{MemSpan{r->key, r->key_len()},
                            kMemtableRecencyBit | r->sequence_number, i, true});
    }
    bool failed = false;
    for (uint32_t i = 0; i < runs.size(); ++i) {
        RunCursor& c = runs[i];
        if (c.deferred) {
            heap.push(HeapEntry{c.deferred_through, c.recency, i, false, true});
            continue;
        }
        while (AdvanceRun(c, read_into, ws)) {
            if (start_len == 0 || !MemSpanLess(c.key, start)) {
                heap.push(HeapEntry{c.key, c.recency, i, false});
                break;
            }
        }
        if (c.failed) { failed = true; break; }
    }

    // ── 7. Merge newest-first per key until the limit. ──
    // Emit into the caller's flat buffer; the last emitted key is addressed by
    // offset there, so duplicate detection allocates nothing either.
    auto emit = [&](const MemSpan& k, const MemSpan& v) {
        ScanBuffer::Entry e;
        e.key_offset = static_cast<uint32_t>(out.bytes.size());
        e.key_len = k.len;
        out.bytes.insert(out.bytes.end(), k.data, k.data + k.len);
        e.value_offset = static_cast<uint32_t>(out.bytes.size());
        e.value_len = v.len;
        out.bytes.insert(out.bytes.end(), v.data, v.data + v.len);
        out.entries.push_back(e);
    };
    auto is_duplicate = [&](const MemSpan& k) {
        if (out.entries.empty()) return false;
        const ScanBuffer::Entry& last = out.entries.back();
        return k.len == last.key_len &&
               (k.len == 0 ||
                std::memcmp(k.data, out.bytes.data() + last.key_offset, k.len) == 0);
    };
    uint64_t mem_items = 0;
    uint64_t disk_items = 0;
    absl::InlinedVector<uint32_t, 16> resumed;
    std::vector<uint8_t> resume_key;
    while (!failed && !heap.empty() && out.entries.size() < limit) {
        HeapEntry top = heap.top();
        heap.pop();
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
            }
            initial_wave();
            for (uint32_t i : resumed) {
                RunCursor& c = runs[i];
                while (AdvanceRun(c, read_into, ws)) {
                    // The complete inclusive covered interval came from the
                    // output. Do not reintroduce older source copies at its end.
                    if (MemSpanLess(c.deferred_through, c.key)) {
                        heap.push(HeapEntry{c.key, c.recency, i, false});
                        break;
                    }
                }
                if (c.failed) { failed = true; break; }
            }
            continue;
        }
        const bool duplicate = is_duplicate(top.key);
        if (top.memtable) {
            MemCursor& c = mem[top.cursor];
            if (!duplicate) {
                const MemtableSlot* r = c.Record();
                emit(MemSpan{r->key, r->key_len()}, MemSpan{r->value, r->value_len()});
                ++mem_items;
                if (out.entries.size() == limit) break;
            }
            if (++c.pos < c.count) {
                const MemtableSlot* r = c.Record();
                heap.push(HeapEntry{MemSpan{r->key, r->key_len()},
                                    kMemtableRecencyBit | r->sequence_number,
                                    top.cursor, true});
            }
        } else {
            RunCursor& c = runs[top.cursor];
            if (!duplicate) {
                emit(c.key, c.value);
                ++disk_items;
                // The caller owns a complete copy of the requested result.
                // Advancing again can refill (and fail on) a page outside the
                // requested range; no cursor is needed once the limit is met.
                if (out.entries.size() == limit) break;
            }
            // The emitted copy is complete; the page may now change.
            if (AdvanceRun(c, read_into, ws)) {
                heap.push(HeapEntry{c.key, c.recency, top.cursor, false});
            } else if (c.failed) {
                failed = true;
            }
        }
    }

    uint64_t pages = 0;
    for (const RunCursor& c : runs) pages += c.pages_read;
    scan_stat_pages_.fetch_add(pages, std::memory_order_relaxed);
    uint64_t decoded = 0;
    for (const RunCursor& c : runs) decoded += c.pages_decoded;
    scan_stat_pages_decoded_.fetch_add(decoded, std::memory_order_relaxed);
    scan_stat_page_bytes_.fetch_add(pages * kPageBytes, std::memory_order_relaxed);
    scan_stat_items_.fetch_add(out.entries.size(), std::memory_order_relaxed);
    scan_stat_memtable_items_.fetch_add(mem_items, std::memory_order_relaxed);
    scan_stat_disk_items_.fetch_add(disk_items, std::memory_order_relaxed);
    // Configuration-sized counters, updated only on the coverage path. The
    // settled/no-redirect path adds neither an atomic update nor a clock read.
    if (deferred_runs != 0)
        scan_stat_runs_deferred_.fetch_add(deferred_runs, std::memory_order_relaxed);
    if (!resumed.empty())
        scan_stat_runs_resumed_.fetch_add(resumed.size(), std::memory_order_relaxed);
    // Merge is complete, so no cursor references a tail buffer any more.
    ws.ReleaseOversizedTails();

    if (failed || std::any_of(runs.begin(), runs.end(),
                              [](const RunCursor& c) { return c.failed; })) {
        // A leased run's pages cannot legitimately disappear; report it as an
        // I/O error rather than returning a silently truncated result.
        const RunCursor* bad = nullptr;
        for (const RunCursor& c : runs) if (c.failed) { bad = &c; break; }
        std::cerr << "[scan] read failure on leased run bucket="
                  << (bad ? bad->metadata->bucket_id : std::string("?"))
                  << " stage=" << (bad && bad->failure ? bad->failure : "?")
                  << " next_page=" << (bad ? bad->next_page : 0) << '\n';
        scan_stat_errors_.fetch_add(1, std::memory_order_relaxed);
        error = std::make_error_code(std::errc::io_error);
        return false;
    }
    uint64_t consulted = 0;
    for (const RunCursor& c : runs) consulted += c.pages_read != 0;
    scan_stat_completed_runs_.fetch_add(consulted, std::memory_order_relaxed);
    scan_stat_completed_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

}  // namespace axiom
