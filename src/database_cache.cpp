#include "database.h"

#include <chrono>
#include <pthread.h>

namespace axiom {

uint64_t Database::CacheMemtableBytes(const MemtableSet* set) {
    if (!set) return 0;
    const auto m = set->GetMemoryUsage();
    // Count actual grow-only storage, including obsolete update versions.
    // Fixed arrays are already fully charged in the generation reservation;
    // cached scan indexes can shrink independently and are not a fill signal.
    return m.arena_allocated + m.record_blocks + m.flush_snapshot_reservation;
}

bool Database::SamplePipelineCache(PipelineCachePolicy::Sample& sample) const {
    // A rotation can wait on the preparer while holding active_set_mutex_. Do
    // not wait for it: Reserve already reclaims synchronously if necessary.
    // Match rotation's active -> queue order; sampling briefly takes each shard
    // read lock, but no shard owner waits for either database lock.
    {
        SharedActiveSetLock active_lock(shutdown_io_, active_set_mutex_, std::try_to_lock);
        if (!active_lock.owns_lock()) return false;
        std::unique_lock<std::mutex> queue_lock(flush_queue_mutex_, std::try_to_lock);
        if (!queue_lock.owns_lock()) return false;
        uint64_t live = 0;
        auto add = [&live](const MemtableSet* set) {
            live += CacheMemtableBytes(set);
        };
        add(active_memtable_set_.load(std::memory_order_relaxed));
        for (const auto& entry : flush_queue_) add(entry.first);
        for (const auto* set : flushing_sets_) add(set);
        sample.retired_bytes = cache_retired_memtable_bytes_;
        sample.admitted_bytes = live + sample.retired_bytes;
    }
    // Crucially outside BOTH database locks. A cache reclaimer must never
    // depend on active-set, queue, WAL, routing, or compaction publication.
    const auto budget = memtable_budget_->GetSnapshot();
    const auto cache = page_cache_->GetStats();
    sample.pipeline_bytes = budget.memtable_limit_bytes;
    sample.reserved_bytes = budget.reserved_bytes;
    sample.minimum_set_bytes = budget.minimum_set_bytes;
    sample.pending_memtables = budget.pending_memtables;
    sample.cache_bytes = budget.cache_reserved_bytes;
    sample.read_requests = cache.hits + cache.misses;
    sample.cache_misses = cache.misses;
    sample.write_sequence = next_sequence_number_.load(std::memory_order_relaxed);
    sample.now_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    return true;
}

bool Database::TryReleaseIdleWritePipeline(uint64_t observed_write_sequence) {
    // Read immutable budget geometry outside database locks. No reservation
    // is released on behalf of live records or their future write growth.
    const auto budget = memtable_budget_->GetSnapshot();
    // Optional maintenance must never wait behind rotation or a preparer that
    // is waiting for immutable retirement. Ask batching workers to drain first;
    // otherwise a lone co-flush member can keep that preparer blocked forever.
    ActiveSetLock active_lock(shutdown_io_, active_set_mutex_, std::try_to_lock);
    if (!active_lock.owns_lock() ||
        next_sequence_number_.load(std::memory_order_relaxed) != observed_write_sequence)
        return false;
    cache_idle_write_drain_.store(true, std::memory_order_release);
    flush_backlog_cv_.notify_all();
    IoAdmissionLock<std::unique_lock<std::mutex>> prepare_lock(shutdown_io_, memtable_prepare_mutex_, std::try_to_lock);
    if (!prepare_lock.owns_lock()) return false;
    // AcquirePreparedMemtableSet (or observed returning writes on a retained
    // tail) rearms this request under the same mutex. Destroy real storage before RAII gives
    // its full growth reservation back; never lend allocated pages on paper.
    memtable_prepare_requested_ = false;
    prepared_memtable_set_.reset();
    prepared_memtable_set_bytes_ = 0;
    prepared_memtable_shards_ = 0;
    prepare_lock.unlock();

    MemtableSet* set = active_memtable_set_.load(std::memory_order_relaxed);
    if (!set) {
        cache_idle_retained_tail_bytes_.store(0, std::memory_order_relaxed);
        return true;
    }
    const bool has_records = set->GetSequenceRange().has_value();
    // Key-sharded insertion rotates when ANY key's home shard is full; the
    // writer-sharded mode can continue in another available shard.
    const bool write_full = set->IsLocked() ||
        (MemtableSet::KeyShardEnabled()
            ? std::any_of(set->GetMemtables().begin(), set->GetMemtables().end(),
                          [](const Memtable* m) { return m->IsFull(); })
            : set->AreAllFull());
    if (PipelineCachePolicy::RetainIdleTail(
            config_.page_cache_idle_tail_policy, budget.memtable_limit_bytes,
            budget.minimum_set_bytes, set->ResidentBudgetBytes(), has_records,
            write_full, force_flush_active_.load(std::memory_order_acquire) ||
                optional_compaction_closed_.load(std::memory_order_acquire))) {
        // The idle-drain flag ABOVE remains set: an incomplete immutable
        // cohort must publish without waiting for this active tail to fill.
        // Leave the tail writable/readable, its ordinal and WAL unchanged.
        if (cache_idle_retained_tail_bytes_.exchange(set->ResidentBudgetBytes(),
                std::memory_order_relaxed) == 0)
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[pipeline-cache] idle-write-tail retained reservation_bytes="
                          << set->ResidentBudgetBytes() << '\n';
            });
        return true;
    }
    cache_idle_retained_tail_bytes_.store(0, std::memory_order_relaxed);
    if (immutable_memtable_sets_.load(std::memory_order_acquire) >=
        std::max<size_t>(1, config_.max_immutable_memtable_sets)) return false;
    // Same writer/reader lifetime protocol as ordinary rotation. A writer
    // arriving after the sequence check either completes in this set before
    // sealing, or takes the existing null-active slow path to a fresh set.
    set->Lock();
    WaitForWriterSlots(set);
    if (set->GetSequenceRange()) {
        std::string wal_path;
        {
            std::lock_guard<std::mutex> wal_lock(wal_mutex_);
            wal_path = current_wal_file_path_;
        }
        {
            std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
            auto readable = PrepareReadableMemoryLocked(set);
            flush_queue_.push_back({set, std::move(wal_path)});
            readable.Commit();
            AccountImmutableMemtableSet();
            flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
            active_memtable_set_.store(nullptr, std::memory_order_release);
        }
        // Keep the existing WAL marker/retirement order, even though there is
        // no successor yet. The next writer reuses the new live WAL normally.
        RotateWALAsync();
        flush_backlog_cv_.notify_all();
        compaction_cv_.notify_all();
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[pipeline-cache] idle-write-tail queued\n";
        });
    } else {
        // An empty activated set has not used its logical L0 slot. Return that
        // ordinal while activation is excluded, so repeated idle/wake cycles
        // cannot create holes in a generation. No durable run is regraded.
        const uint64_t ordinal = set->L0GenerationSeq() *
            std::max<uint32_t>(1, config_.k_l0) + set->L0GenerationSlot();
        uint64_t next = ordinal + 1;
        if (!next_l0_set_ordinal_.compare_exchange_strong(next, ordinal,
                std::memory_order_relaxed)) std::terminate();
        active_memtable_set_.store(nullptr, std::memory_order_release);
        active_lock.unlock();
        // Unrelated returning writers and disk reads can progress while an
        // already-registered scan finishes. Its reservation stays charged.
        WaitForMemtableSetUsers(set);
        delete set;
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[pipeline-cache] idle-empty-write-set released\n";
        });
    }
    return true;
}

bool Database::TryRearmIdleWritePipeline() {
    // Retaining the active tail does not mean abandoning background successor
    // preparation once writes resume. Never block the sampler behind rotation
    // or a preparer waiting for old owners; the Put slow path can also rearm.
    SharedActiveSetLock active_lock(shutdown_io_, active_set_mutex_, std::try_to_lock);
    if (!active_lock.owns_lock()) return false;
    const auto* set = active_memtable_set_.load(std::memory_order_relaxed);
    if (!set || !cache_idle_retained_tail_bytes_.load(std::memory_order_relaxed))
        return true;
    IoAdmissionLock<std::unique_lock<std::mutex>> prepare_lock(shutdown_io_, memtable_prepare_mutex_, std::try_to_lock);
    if (!prepare_lock.owns_lock()) return false;
    requested_memtable_set_bytes_ = AdaptiveSetBytes();
    requested_memtable_shards_ = set->GetCount();
    memtable_prepare_requested_ = true;
    memtable_prepare_cv_.notify_all();
    return true;
}

void Database::PageCacheThreadMain() {
    pthread_setname_np(pthread_self(), "axiom-cache");
    PipelineCachePolicy policy;
    std::unique_lock<std::mutex> lock(page_cache_thread_mutex_);
    while (!page_cache_thread_cv_.wait_for(lock, std::chrono::milliseconds(250),
            [this] { return page_cache_thread_stop_; })) {
        lock.unlock();
        PipelineCachePolicy::Sample sample;
        if (SamplePipelineCache(sample)) {
            const auto decision = policy.Observe(sample);
            cache_target_bytes_.store(decision.target_bytes, std::memory_order_relaxed);
            cache_write_headroom_bytes_.store(decision.write_headroom_bytes, std::memory_order_relaxed);
            cache_fill_bps_.store(decision.fill_bytes_per_sec, std::memory_order_relaxed);
            cache_drain_bps_.store(decision.drain_bytes_per_sec, std::memory_order_relaxed);
            try {
                if (decision.idle_writes)
                    TryReleaseIdleWritePipeline(sample.write_sequence);
                else {
                    cache_idle_write_drain_.store(false, std::memory_order_release);
                    if (cache_idle_retained_tail_bytes_.load(std::memory_order_relaxed) &&
                        TryRearmIdleWritePipeline())
                        cache_idle_retained_tail_bytes_.store(0, std::memory_order_relaxed);
                }
                page_cache_->SetElasticTarget(decision.target_bytes, decision.write_headroom_bytes);
            } catch (const std::exception& e) {
                // Reclaim failure keeps its physical reservation. Do not
                // silently overcommit, and do not terminate a DB for a cache
                // optimization. Stop speculative growth; admission still
                // retries the bounded reclaimer when it actually needs bytes.
                LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                    log << "[pipeline-cache] maintenance stopped: " << e.what() << '\n';
                });
                return;
            }
        }
        lock.lock();
    }
}

std::error_code Database::StopPageCacheThread() {
    if (!page_cache_thread_.joinable()) return {};
    {
        std::lock_guard<std::mutex> lock(page_cache_thread_mutex_);
        page_cache_thread_stop_ = true;
    }
    page_cache_thread_cv_.notify_all();
    page_cache_thread_.join();
    std::error_code error;
    try { page_cache_->SetElasticTarget(0, 0); }
    catch (const std::system_error& failure) { error = failure.code(); }
    catch (const std::bad_alloc&) { error = {ENOMEM, std::system_category()}; }
    // A refused discard has invalidated its keys and retained its full loan.
    // The cache still owns those mappings until physical destruction. Return
    // the error after resize/shard locks unwind; Close must join every other
    // borrower before reporting it, and failed construction keeps its cause.
    cache_target_bytes_.store(0, std::memory_order_relaxed);
    cache_idle_retained_tail_bytes_.store(0, std::memory_order_relaxed);
    return error;
}

}  // namespace axiom
