#include "physical_run_lifetime.h"
#include "physical_run_files.h"
#include "storage_io.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <fcntl.h>
#include <stdexcept>

namespace axiom {
namespace {
std::string Witness(std::string path) {
    path.replace(path.size() - 4, 4, ".trl");
    return path;
}
uint64_t FileSize(const std::string& path, std::error_code& error) {
    const uint64_t bytes = storage::fs::file_size(path, error);
    if (error == std::errc::no_such_file_or_directory) { error.clear(); return 0; }
    return error ? 0 : bytes;
}
} // namespace

PhysicalRunView::PhysicalRunView(std::shared_ptr<PhysicalRunFiles> files,
                               uint64_t first, uint64_t last)
    : files_(std::move(files)), first_(first), last_(last) {
    if (first > last) throw std::invalid_argument("reversed physical run view");
    files_->Attach(this);
}
PhysicalRunView::~PhysicalRunView() { files_->Detach(this); }

PhysicalRunFiles::PhysicalRunFiles(std::string directory, std::string bucket,
                                 uint64_t file_number, std::shared_ptr<PhysicalFileStats> stats,
                                 BeforeUnlink before_unlink)
    : directory_(directory.begin(), directory.end()), bucket_(bucket.begin(), bucket.end()),
      file_number_(file_number), stats_(std::move(stats)), before_unlink_(std::move(before_unlink)) {
    if (file_number == UINT64_MAX || !stats_) throw std::invalid_argument("invalid physical run owner");
}
PhysicalRunFiles::~PhysicalRunFiles() {
    // Every view owns this object. Only unreferenced files can reach here.
    try {
        if (auto error = ReclaimLocked()) stats_->reclamation_errors.fetch_add(1, std::memory_order_relaxed);
    } catch (...) {
        stats_->reclamation_errors.fetch_add(1, std::memory_order_relaxed);
    }
    for (const auto& file : read_handles_)
        if (storage::close(file.second.handle) != 0)
            stats_->reclamation_errors.fetch_add(1, std::memory_order_relaxed);
}
std::string PhysicalRunFiles::Path(uint64_t sstable) const {
    return SstablePath(std::string(directory_.data(), directory_.size()),
                       std::string(bucket_.data(), bucket_.size()), sstable, file_number_);
}
std::shared_ptr<PhysicalRunView> PhysicalRunFiles::Pin(uint64_t first, uint64_t last) {
    return std::allocate_shared<PhysicalRunView>(
        TrackedHeapAllocator<PhysicalRunView, TrackedHeapTag::kPhysicalFiles>{},
        shared_from_this(), first, last);
}
std::shared_ptr<PhysicalRunView> PhysicalRunFiles::PinOpened(const uint64_t* ids, size_t count) {
    if (count == 0) return {};
    const auto bounds = ids ? std::minmax_element(ids, ids + count)
                            : std::pair<const uint64_t*, const uint64_t*>{};
    auto view = Pin(ids ? *bounds.first : 0, ids ? *bounds.second : count - 1);
    view->read_handles_.resize(count);
    // Register ownership per metadata image, never per page read. If this
    // open or any later publication step throws, destruction of the view
    // releases its exact files without disturbing older images' handles.
    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t i = 0; i < count; ++i) {
        const uint64_t id = ids ? ids[i] : i;
        auto found = read_handles_.find(id);
        if (found == read_handles_.end()) {
            const auto path = Path(id);
            int fd;
            do { fd = storage::open(path.c_str(), O_RDONLY | O_DIRECT); }
            while (fd < 0 && errno == EINTR);
            if (fd < 0)
                throw std::system_error(errno ? errno : EIO, std::system_category(),
                                        "open published SSTable: " + path);
            try {
                found = read_handles_.emplace(id, ReadFile{fd, 0}).first;
            } catch (...) {
                storage::close(fd);
                throw;
            }
        }
        view->read_handles_[i] = {id, found->second.handle};
        ++found->second.views;
    }
    return view;
}
void PhysicalRunFiles::CloseReadHandleLocked(uint64_t sstable) noexcept {
    const auto found = read_handles_.find(sstable);
    if (found == read_handles_.end()) return;
    if (storage::close(found->second.handle) != 0)
        stats_->reclamation_errors.fetch_add(1, std::memory_order_relaxed);
    read_handles_.erase(found);
}
void PhysicalRunFiles::Attach(PhysicalRunView* view) {
    std::lock_guard<std::mutex> lock(mutex_);
    view->next_ = views_;
    if (views_) views_->previous_ = view;
    views_ = view;
    pinned_first_ = std::min(pinned_first_, view->first_);
    pinned_last_ = std::max(pinned_last_, view->last_);
}
void PhysicalRunFiles::Detach(PhysicalRunView* view) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& file : view->read_handles_) {
        if (file.handle < 0) continue; // unfinished failed-publication slot
        const auto found = read_handles_.find(file.id);
        if (--found->second.views == 0) CloseReadHandleLocked(file.id);
    }
    if (view->previous_) view->previous_->next_ = view->next_;
    else views_ = view->next_;
    if (view->next_) view->next_->previous_ = view->previous_;
    // Interior leases cannot release any file. Recompute only a changed
    // boundary, using a conservative union of the remaining SST intervals.
    if (view->first_ != pinned_first_ && view->last_ != pinned_last_) return;
    const uint64_t old_first = pinned_first_, old_last = pinned_last_;
    pinned_first_ = UINT64_MAX;
    pinned_last_ = 0;
    for (auto* current = views_; current; current = current->next_) {
        pinned_first_ = std::min(pinned_first_, current->first_);
        pinned_last_ = std::max(pinned_last_, current->last_);
    }
    if (views_ && old_first == pinned_first_ && old_last == pinned_last_) return;
    try {
        if (auto error = ReclaimLocked()) stats_->reclamation_errors.fetch_add(1, std::memory_order_relaxed);
    } catch (...) {
        stats_->reclamation_errors.fetch_add(1, std::memory_order_relaxed);
    }
}
std::error_code PhysicalRunFiles::RetirePath(const std::string& path) {
    const std::string name = std::filesystem::path(path).filename().string();
    const size_t dash = name.rfind('-'), dot = name.rfind(".sst");
    uint64_t sstable = 0;
    if (dash == std::string::npos || dot == std::string::npos || dot + 4 != name.size() || dot <= dash + 1)
        return std::make_error_code(std::errc::invalid_argument);
    const auto parsed = std::from_chars(name.data() + dash + 1, name.data() + dot, sstable, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != name.data() + dot || path != Path(sstable))
        return std::make_error_code(std::errc::invalid_argument);
    return Retire(sstable);
}
std::error_code PhysicalRunFiles::Retire(uint64_t sstable) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto position = std::lower_bound(obsolete_.begin(), obsolete_.end(), sstable,
        [](const auto& file, uint64_t id) { return file.sstable < id; });
    if (position != obsolete_.end() && position->sstable == sstable)
        return Pinned(sstable) ? std::error_code{} : ReclaimLocked();
    std::error_code error;
    const std::string path = Path(sstable);
    const uint64_t data = FileSize(path, error);
    if (error) return error;
    const uint64_t witness = FileSize(Witness(path), error);
    if (error) return error;
    if (data == 0 && witness == 0) {
        const bool data_exists = storage::fs::exists(path, error);
        if (error) return error;
        const bool witness_exists = storage::fs::exists(Witness(path), error);
        if (error || (!data_exists && !witness_exists)) return error;
    }
    // Own the retry entry before charging bytes or making any unlink visible.
    // Allocation failure leaves both the files and their accounting unchanged.
    // Source prefixes normally append; no full-list scan is needed per retire.
    const auto inserted = obsolete_.insert(position, {sstable, data + witness});
    stats_->obsolete_sstables.fetch_add(1, std::memory_order_relaxed);
    stats_->obsolete_bytes.fetch_add(data + witness, std::memory_order_relaxed);
    if (!Pinned(sstable)) {
        error = UnlinkLocked(sstable, data + witness);
        if (!error) obsolete_.erase(inserted);
    }
    return error;
}
bool PhysicalRunFiles::Pinned(uint64_t sstable) const {
    return views_ && pinned_first_ <= sstable && sstable <= pinned_last_;
}
std::error_code PhysicalRunFiles::UnlinkLocked(uint64_t sstable, uint64_t bytes) {
    if (before_unlink_) before_unlink_(sstable);
    // Pinned metadata views prevent reaching this boundary. Close before
    // unlink so the raw pool can reclaim the file's blocks immediately.
    CloseReadHandleLocked(sstable);
    std::error_code error;
    const std::string path = Path(sstable);
    storage::fs::remove(path, error);
    if (error) return error;
    storage::fs::remove(Witness(path), error);
    if (error) return error;
    stats_->obsolete_sstables.fetch_sub(1, std::memory_order_relaxed);
    stats_->obsolete_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    stats_->reclaimed_sstables.fetch_add(1, std::memory_order_relaxed);
    return {};
}
std::error_code PhysicalRunFiles::ReclaimLocked() {
    size_t kept = 0;
    for (size_t index = 0; index < obsolete_.size(); ++index) {
        const auto file = obsolete_[index];
        if (Pinned(file.sstable)) { obsolete_[kept++] = file; continue; }
        const auto preserve_remaining = [&] {
            for (; index < obsolete_.size(); ++index) obsolete_[kept++] = obsolete_[index];
            obsolete_.resize(kept);
        };
        std::error_code error;
        try {
            error = UnlinkLocked(file.sstable, file.bytes);
        } catch (...) {
            // Earlier successes have already reduced the counters. They must
            // disappear from the retry list even if a later callback throws.
            preserve_remaining();
            throw;
        }
        if (error) {
            preserve_remaining();
            return error;
        }
    }
    obsolete_.resize(kept);
    if (obsolete_.empty()) decltype(obsolete_){}.swap(obsolete_);
    return {};
}

} // namespace axiom
