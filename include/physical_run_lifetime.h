#pragma once

#include "heap_accounting.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>

namespace axiom {

struct PhysicalFileStats {
    std::atomic<uint64_t> obsolete_sstables{0};
    std::atomic<uint64_t> obsolete_bytes{0}; // SST plus persistence-only witness.
    std::atomic<uint64_t> reclaimed_sstables{0};
    std::atomic<uint64_t> reclamation_errors{0};
};

class PhysicalRunFiles;

// One per immutable metadata image, shared by its readers. Bounds cover that
// image's SST ids conservatively; retired source prefixes are strictly below
// its first id. Neither registration nor copying a read lease touches disk.
class PhysicalRunView {
public:
    PhysicalRunView(std::shared_ptr<PhysicalRunFiles> files, uint64_t first, uint64_t last);
    ~PhysicalRunView();
    PhysicalRunView(const PhysicalRunView&) = delete;
    PhysicalRunView& operator=(const PhysicalRunView&) = delete;
private:
    friend class PhysicalRunFiles;
    std::shared_ptr<PhysicalRunFiles> files_;
    uint64_t first_, last_;
    PhysicalRunView* previous_ = nullptr;
    PhysicalRunView* next_ = nullptr;
};

// Per physical run, never per key or route. The obsolete list contains only
// physical SST identities awaiting held metadata views, not live record state.
// Call Retire only AFTER durable metadata invalidation and current publication
// have stopped exposing that file. This ordering also ensures replacing a
// current metadata image under the publication lock cannot reclaim its files.
class PhysicalRunFiles : public std::enable_shared_from_this<PhysicalRunFiles> {
public:
    using BeforeUnlink = std::function<void(uint64_t sstable)>;
    PhysicalRunFiles(std::string directory, std::string bucket, uint64_t file_number,
                     std::shared_ptr<PhysicalFileStats> stats, BeforeUnlink before_unlink = {});
    ~PhysicalRunFiles();
    std::shared_ptr<PhysicalRunView> Pin(uint64_t first, uint64_t last);
    std::error_code Retire(uint64_t sstable);
    std::error_code RetirePath(const std::string& path);
    uint64_t file_number() const { return file_number_; }

private:
    friend class PhysicalRunView;
    void Attach(PhysicalRunView* view);
    void Detach(PhysicalRunView* view) noexcept;
    std::error_code ReclaimLocked();
    std::error_code UnlinkLocked(uint64_t sstable, uint64_t bytes);
    bool Pinned(uint64_t sstable) const;
    std::string Path(uint64_t sstable) const;
    using String = std::basic_string<char, std::char_traits<char>,
        TrackedHeapAllocator<char, TrackedHeapTag::kPhysicalFiles>>;
    struct ObsoleteFile { uint64_t sstable, bytes; };
    String directory_, bucket_;
    uint64_t file_number_;
    std::shared_ptr<PhysicalFileStats> stats_;
    BeforeUnlink before_unlink_;
    std::mutex mutex_;
    PhysicalRunView* views_ = nullptr;
    uint64_t pinned_first_ = UINT64_MAX, pinned_last_ = 0;
    TrackedHeapVector<ObsoleteFile, TrackedHeapTag::kPhysicalFiles> obsolete_;
};

} // namespace axiom
