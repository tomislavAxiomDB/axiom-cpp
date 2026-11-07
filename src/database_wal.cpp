#include "database.h"
#include "wal_frame.h"
#include "wal_flush_coverage.h"
#include <cstring>

namespace axiom {
Status Database::EnqueueWalBatch(const WriteOptions& options, const WriteBatch& batch,
                                 uint64_t first, uint64_t* mark) {
    if (config_.disable_wal || wal_replaying_.load(std::memory_order_acquire)) return {};
    if (const int error = wal_error_.load(std::memory_order_acquire))
        return Status::FromError(std::error_code(error, std::system_category()));
    const auto header = wal_frame::Header(wal_frame::kBatchMagic, batch.ByteSize(), first);
    std::array<uint8_t, wal_frame::kTrailer> trailer{};
    wal_frame::Store64(trailer.data(), wal_frame::Checksum(batch.Data().data(), batch.ByteSize()));
    const Slice spans[] = {{header.data(), header.size()}, batch.Data(), {trailer.data(), trailer.size()}};
    const size_t bytes = header.size() + batch.ByteSize() + trailer.size();
    const size_t cells = (bytes + kWalCellPayload - 1) / kWalCellPayload;
    uint64_t position;
    if (options.no_slowdown) {
        if (cells > kWalRingCells) return Status::Busy("batch requires WAL ring drainage");
        position = wal_ring_enq_.position.load(std::memory_order_relaxed);
        for (size_t i = 0; i < cells; ++i)
            if (wal_ring_[(position + i) & (kWalRingCells - 1)].seq.load(std::memory_order_acquire) != position + i)
                return Status::Busy("WAL ring capacity is full");
        if (!wal_ring_enq_.position.compare_exchange_strong(position, position + cells, std::memory_order_relaxed))
            return Status::Busy("another WAL producer acquired capacity");
    } else position = wal_ring_enq_.position.fetch_add(cells, std::memory_order_relaxed);
    // The entire frame owns contiguous ring positions. Rotation cannot divide
    // it, and even a batch larger than the ring streams through bounded cells.
    size_t span = 0, offset = 0, remaining = bytes;
    for (size_t i = 0; i < cells; ++i) {
        const uint64_t pos = position + i;
        auto& cell = wal_ring_[pos & (kWalRingCells - 1)];
        while (cell.seq.load(std::memory_order_acquire) != pos)
            std::this_thread::yield();
        cell.kind = i == 0 ? 2 : 3;
        cell.op_seq = first + batch.Count() - 1;
        cell.key_len = std::min(remaining, kWalCellPayload);
        cell.value_len = i + 1 == cells;
        size_t copied = 0;
        while (copied < cell.key_len) {
            const size_t take = std::min(size_t(cell.key_len) - copied, spans[span].size() - offset);
            std::memcpy(cell.payload + copied, spans[span].data() + offset, take);
            copied += take; offset += take;
            if (offset == spans[span].size()) { ++span; offset = 0; }
        }
        remaining -= cell.key_len;
        cell.seq.store(pos + 1, std::memory_order_release);
    }
    *mark = position + cells;
    // Every reserved position was published even if the consumer failed while
    // this frame streamed through the bounded ring. Do not publish memory on
    // an already-known WAL failure; recovery may still see an uncertain frame.
    return Status::FromError(std::error_code(wal_error_.load(std::memory_order_acquire), std::system_category()));
}

Status Database::WaitForWal(uint64_t mark) {
    if (config_.disable_wal) return Status::InvalidArgument("sync requires WAL enabled");
    if (const int error = wal_error_.load(std::memory_order_acquire))
        return Status::FromError(std::error_code(error, std::system_category()));
    if (wal_durable_before_.load(std::memory_order_acquire) >= mark) return {};
    // Waiting for this database's durable prefix is foreground engine work.
    // Public transactions release publication/key ownership before this call;
    // counting the wait as time between requests misreports blocked clients as
    // idle capacity to the pressure scheduler. Enter supports nested callers.
    const auto caller = caller_slack_.Enter();
    auto wanted = wal_sync_wanted_.load(std::memory_order_relaxed);
    while (wanted < mark && !wal_sync_wanted_.compare_exchange_weak(wanted, mark, std::memory_order_release)) {}
    {
        std::lock_guard<std::mutex> wake(wal_drain_mutex_);
        wal_drain_cv_.notify_one();
    }
    std::unique_lock<std::mutex> lock(wal_sync_mutex_);
    wal_durable_cv_.wait(lock, [&] {
        return wal_durable_before_.load(std::memory_order_acquire) >= mark || wal_error_.load(std::memory_order_acquire);
    });
    return Status::FromError(std::error_code(wal_error_.load(std::memory_order_acquire), std::system_category()));
}

void Database::RememberWalError(int error) {
    bool first = false;
    const int failure = error ? error : EIO;
    {
        std::lock_guard<std::mutex> lock(wal_sync_mutex_);
        int expected = 0;
        first = wal_error_.compare_exchange_strong(expected, failure, std::memory_order_release);
    }
    wal_durable_cv_.notify_all();
    shutdown_io_.NotifyAdmissionWaiters();
    if (first) LogDiagnostic(LogLevel::Error, "wal", [&](std::ostream& log) {
        log << "[wal] sticky error errno=" << failure << "; reopen required\n";
    });
}

size_t Database::MaximumWalPayload() const {
    // Encoded key/value bytes and operation headers fit inside the memory
    // needed for their prepared records. Include the fixed batch header.
    const size_t per_shard = std::max(config_.max_memtable_size, config_.max_adaptive_memtable_size);
    if (!config_.memtable_pipeline_budget_bytes && config_.num_memtables &&
        per_shard > (SIZE_MAX - wal_frame::kHeader) / config_.num_memtables)
        throw std::overflow_error("configured WAL replay limit overflows");
    const size_t budget = config_.memtable_pipeline_budget_bytes ? config_.memtable_pipeline_budget_bytes :
        per_shard * config_.num_memtables;
    if (budget > SIZE_MAX - wal_frame::kHeader)
        throw std::overflow_error("configured WAL replay limit overflows");
    return budget + wal_frame::kHeader;
}

void Database::AdvanceWalCoverage() {
    if (config_.disable_wal || wal_replaying_.load(std::memory_order_acquire)) return;
    if (wal_error_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> serial(wal_coverage_mutex_);
    uint64_t before = write_sequences_.CompletedBefore(next_sequence_number_);
    {
        // Rotation transfers ownership under this queue lock. Pin the active
        // pointer while inspecting it, without taking active_set_mutex_: a
        // writer may hold that mutex waiting for this flush to free capacity.
        std::lock_guard<std::mutex> queue(flush_queue_mutex_);
        const auto include = [&](const MemtableSet* set) {
            if (set) if (const auto range = set->GetSequenceRange()) before = std::min(before, range->first);
        };
        static thread_local HazardSlotDomain<MemtableSet>::Lease lease;
        auto& hazard = reader_hazards_.Acquire(lease).value;
        for (;;) {
            auto* active = active_memtable_set_.load(std::memory_order_acquire);
            hazard.store(active, std::memory_order_release);
            if (active_memtable_set_.load(std::memory_order_acquire) != active) continue;
            include(active); break;
        }
        hazard.store(nullptr, std::memory_order_release);
        for (const auto& item : flush_queue_) include(item.first);
        for (const auto* set : flushing_sets_) include(set);
    }
    if (before > wal_covered_before_.load(std::memory_order_acquire)) {
        if (wal_before_coverage_test_hook_) wal_before_coverage_test_hook_();
        try { wal_flush_coverage_->Publish(before); }
        catch (const std::system_error& error) {
            // Retain the original log and replay floor on failure. No later
            // synchronous caller may receive a successful acknowledgement.
            RememberWalError(error.code().value());
            return;
        }
        // Compaction may discard/rewrite older versions only AFTER the proof
        // is durable. Recovery skips that same exclusive sequence prefix.
        auto previous = wal_covered_before_.load(std::memory_order_relaxed);
        while (previous < before && !wal_covered_before_.compare_exchange_weak(
            previous, before, std::memory_order_release)) {}
    }
    const uint64_t covered = wal_covered_before_.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> logs(wal_metadata_mutex_);
    std::vector<std::string> obsolete;
    for (const auto& entry : wal_metadata_)
        if (entry.second.second < covered) obsolete.push_back(entry.first);
    try { wal_flush_coverage_->RetireCoveredLogs(obsolete); }
    catch (const std::system_error& error) {
        RememberWalError(error.code().value());
        return;
    }
    for (const auto& path : obsolete) wal_metadata_.erase(path);
}

void Database::ReplayWal(const std::vector<std::string>& paths) {
    const uint64_t covered = wal_covered_before_.load(std::memory_order_acquire);
    uint64_t next = next_sequence_number_.load(std::memory_order_relaxed);
    try {
        for (const auto& path : paths) {
            wal_frame::Read(path, MaximumWalPayload(), [&](uint64_t first, const WriteBatch& batch) {
                const uint64_t end = first + batch.Count();
                next = std::max(next, end);
                if (end <= covered) return;
                class Remaining final : public WriteBatch::Handler {
                public:
                    WriteBatch batch;
                    uint64_t sequence, before;
                    Remaining(uint64_t s, uint64_t b) : sequence(s), before(b) {}
                    Status Record(WriteBatch::Type type, uint32_t family, Slice key, Slice value) override {
                        if (sequence++ < before) return {};
                        if (type == WriteBatch::Type::kPut) return batch.Put(key, value, family);
                        if (type == WriteBatch::Type::kDelete) return batch.Delete(key, family);
                        if (type == WriteBatch::Type::kMerge) return batch.Merge(key, value, family);
                        return batch.DeleteRange(key, value, family);
                    }
                } remaining(first, covered);
                const WriteBatch* image = &batch;
                if (first < covered) {
                    const auto filtered = batch.Iterate(remaining);
                    if (!filtered.ok()) throw std::runtime_error(filtered.ToString());
                    image = &remaining.batch; first = covered;
                }
                // Construction has no external clients or snapshots. Publish
                // original sequence identities; the retention floor protects
                // these versions throughout any concurrent recovery flushes.
                next_sequence_number_.store(first, std::memory_order_relaxed);
                const auto status = WriteBatchImpl({}, *image);
                next_sequence_number_.store(next, std::memory_order_relaxed);
                if (!status.ok()) throw std::runtime_error("WAL replay: " + status.ToString());
            }, false, config_.wal_max_bytes_threshold);
        }
        next_sequence_number_.store(next, std::memory_order_relaxed);
        ForceFlush();
        wal_flush_coverage_->Publish(next);
        wal_covered_before_.store(next, std::memory_order_release);
        wal_flush_coverage_->RetireCoveredLogs(paths);
        wal_replaying_.store(false, std::memory_order_release);
    } catch (...) {
        // The constructor owns terminal drain of every actually started
        // worker. Normal Shutdown would flush partial replay and could replace
        // the original exception. Keep the old boundary; already committed
        // outputs are exact-sequence copies and uncovered logs stay authority.
        next_sequence_number_.store(covered, std::memory_order_relaxed);
        throw;
    }
}
} // namespace axiom
