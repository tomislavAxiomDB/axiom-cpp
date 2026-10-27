#include "process_memory.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <linux/fs.h>
#include <malloc.h>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

namespace axiom {
std::string diagnostic_proc_root;


VmaMemoryUsage& VmaMemoryUsage::operator+=(const VmaMemoryUsage& other) {
    virtual_kib += other.virtual_kib;
    rss_kib += other.rss_kib;
    pss_kib += other.pss_kib;
    anonymous_kib += other.anonymous_kib;
    private_clean_kib += other.private_clean_kib;
    private_dirty_kib += other.private_dirty_kib;
    shared_clean_kib += other.shared_clean_kib;
    shared_dirty_kib += other.shared_dirty_kib;
    swap_kib += other.swap_kib;
    vmas += other.vmas;
    return *this;
}

namespace {

struct VmaRecord {
    uint64_t start = 0;
    uint64_t end = 0;
    std::string permissions;
    std::string path;
    VmaMemoryUsage usage;
};

void ClassifyRecords(const std::vector<VmaRecord>& records,
                     ProcessMemorySnapshot& result);

uint64_t KibValue(const std::string& line) {
    const char* p = line.c_str();
    while (*p && !std::isdigit(static_cast<unsigned char>(*p))) ++p;
    uint64_t value = 0;
    while (*p && std::isdigit(static_cast<unsigned char>(*p))) {
        value = value * 10 + static_cast<unsigned>(*p - '0');
        ++p;
    }
    return value;
}

bool ParseHeader(const std::string& line, VmaRecord& out) {
    const std::size_t dash = line.find('-');
    const std::size_t first_space = line.find(' ');
    if (dash == std::string::npos || first_space == std::string::npos ||
        dash > first_space) {
        return false;
    }

    unsigned long long start = 0;
    unsigned long long end = 0;
    unsigned long long offset = 0;
    unsigned long long inode = 0;
    char permissions[5]{};
    char device[32]{};
    int consumed = 0;
    const int fields = std::sscanf(
        line.c_str(), "%llx-%llx %4s %llx %31s %llu %n",
        &start, &end, permissions, &offset, device, &inode, &consumed);
    if (fields != 6 || end < start || consumed <= 0) return false;

    out = {};
    out.start = start;
    out.end = end;
    out.permissions = permissions;
    out.path = line.substr(static_cast<std::size_t>(consumed));
    out.path.erase(out.path.begin(),
                   std::find_if(out.path.begin(), out.path.end(),
                                [](unsigned char c) { return !std::isspace(c); }));
    out.usage.virtual_kib = (end - start) / 1024;
    out.usage.vmas = 1;
    return true;
}

bool IsNamed(const std::string& path, const char* name) {
    return path == std::string("[anon:") + name + "]";
}

bool IsNamedPrefix(const std::string& path, const char* prefix) {
    return path.rfind(std::string("[anon:") + prefix, 0) == 0;
}

bool IsNoAccess(const VmaRecord& record) {
    return record.permissions.rfind("---", 0) == 0;
}

bool IsReadWritePrivate(const VmaRecord& record) {
    return record.permissions.rfind("rw-p", 0) == 0;
}

bool IsThreadStack(const std::vector<VmaRecord>& records, std::size_t index) {
    const VmaRecord& current = records[index];
    if (current.path == "[stack]" || current.path.rfind("[stack:", 0) == 0)
        return true;
    if (IsNamedPrefix(current.path, "axiom-thread-stack") ||
        IsNamedPrefix(current.path, "ycsb-thread-stack")) {
        return true;
    }
    if (!current.path.empty() || current.permissions.size() < 2 ||
        current.permissions[0] != 'r' || current.permissions[1] != 'w' ||
        current.usage.virtual_kib < 128 || current.usage.virtual_kib > 65536 ||
        index == 0) {
        return false;
    }
    const VmaRecord& guard = records[index - 1];
    return guard.end == current.start && guard.path.empty() &&
           guard.permissions.rfind("---", 0) == 0 &&
           guard.usage.virtual_kib <= 1024;
}

bool IsThreadStackGuard(const std::vector<VmaRecord>& records,
                        std::size_t index) {
    if (index + 1 >= records.size()) return false;
    const VmaRecord& current = records[index];
    if (!current.path.empty() || !IsNoAccess(current)) return false;
    const VmaRecord& next = records[index + 1];
    return current.end == next.start && IsThreadStack(records, index + 1);
}

// glibc non-main arenas are allocated as 64 MiB-aligned heap regions on
// 64-bit Linux. Adjacent arena mappings coalesce in /proc/*/smaps, so one RW
// VMA may span several complete regions and a committed prefix of the final
// region. The latter is followed by PROT_NONE through the next 64 MiB
// boundary. We also reconcile committed bytes with mallinfo2().arena; the
// geometry classification remains observable even if a concurrent arena
// change makes that adjacent counter comparison non-zero.
void IdentifyGlibcNonmainArenas(const std::vector<VmaRecord>& records,
                                std::vector<bool>& committed,
                                std::vector<bool>& reserved) {
    constexpr uint64_t kArenaRegionBytes = 64ULL * 1024 * 1024;
    committed.assign(records.size(), false);
    reserved.assign(records.size(), false);
    for (std::size_t i = 0; i < records.size(); ++i) {
        const VmaRecord& current = records[i];
        if (!current.path.empty() || !IsReadWritePrivate(current) ||
            current.start % kArenaRegionBytes != 0 ||
            current.end <= current.start) {
            continue;
        }
        if (current.end % kArenaRegionBytes == 0) {
            committed[i] = true;
            continue;
        }
        if (current.end >
            std::numeric_limits<uint64_t>::max() -
                (kArenaRegionBytes - 1)) {
            continue;
        }
        const uint64_t region_end =
            (current.end + kArenaRegionBytes - 1) /
            kArenaRegionBytes * kArenaRegionBytes;
        if (i + 1 >= records.size()) continue;
        const VmaRecord& tail = records[i + 1];
        if (tail.start == current.end && tail.end == region_end &&
            tail.path.empty() && IsNoAccess(tail)) {
            committed[i] = true;
            reserved[i + 1] = true;
        }
    }
}

int64_t SignedDifference(uint64_t lhs, uint64_t rhs) {
    if (lhs >= rhs) {
        const uint64_t delta = lhs - rhs;
        return delta > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
            ? std::numeric_limits<int64_t>::max()
            : static_cast<int64_t>(delta);
    }
    const uint64_t delta = rhs - lhs;
    return delta > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
        ? std::numeric_limits<int64_t>::min()
        : -static_cast<int64_t>(delta);
}

VmaMemoryUsage Sum(std::initializer_list<VmaMemoryUsage> values) {
    VmaMemoryUsage out;
    for (const auto& value : values) out += value;
    return out;
}

void CaptureGlibcCounters(ProcessMemorySnapshot& result) {
#if defined(__GLIBC__)
    const auto malloc = mallinfo2();
    result.glibc_counters_valid = true;
    result.glibc_arena_bytes = malloc.arena;
    result.glibc_mmap_bytes = malloc.hblkhd;
    result.glibc_mmap_count = malloc.hblks;
    result.glibc_inuse_bytes = malloc.uordblks;
    result.glibc_free_bytes = malloc.fordblks;
    const uint64_t arena_vma_bytes = result.GlibcArenaTotal().virtual_kib * 1024;
    result.glibc_arena_vma_gap_bytes =
        SignedDifference(arena_vma_bytes, result.glibc_arena_bytes);
    result.glibc_arena_vma_exact = result.glibc_arena_vma_gap_bytes == 0;
#else
    (void)result;
#endif
}

#if defined(PAGEMAP_SCAN) && defined(PAGE_IS_PFNZERO)
bool ReadVmaResidency(int fd, VmaRecord& record, uint64_t page_bytes,
                      ProcessMemorySnapshot& sample) {
    // The x86 gate page lies outside the process's user address range and is
    // reported with zero RSS by smaps. PAGEMAP_SCAN correctly rejects that
    // address, so preserve its virtual-only ledger entry without an ioctl.
    if (record.path == "[vsyscall]") return true;
    constexpr uint64_t kWalkBytes = 256ULL << 20;
    // Fixed scratch, not one byte/word per virtual or resident page. The kernel
    // coalesces adjacent equal categories; fragmented results resume at walk_end.
    std::array<page_region, 256> regions{};
    for (uint64_t start = record.start; start < record.end;) {
        const uint64_t end = start + std::min(kWalkBytes, record.end - start);
        pm_scan_arg arg{};
        arg.size = sizeof(arg);
        arg.start = start;
        arg.end = end;
        arg.vec = reinterpret_cast<uintptr_t>(regions.data());
        arg.vec_len = regions.size();
        arg.category_anyof_mask = PAGE_IS_PRESENT | PAGE_IS_SWAPPED;
        arg.return_mask = PAGE_IS_PRESENT | PAGE_IS_SWAPPED |
                          PAGE_IS_PFNZERO | PAGE_IS_FILE;
        // flags remains ZERO: this never installs write protection, faults,
        // pins or otherwise changes the observed mappings.
        const auto scan_begin = std::chrono::steady_clock::now();
        const int count = ::ioctl(fd, PAGEMAP_SCAN, &arg);
        const uint64_t scan_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - scan_begin).count());
        ++sample.resident_scan_calls;
        sample.resident_scan_max_ns = std::max(sample.resident_scan_max_ns, scan_ns);
        if (count < 0 || static_cast<size_t>(count) > regions.size() ||
            arg.walk_end <= start || arg.walk_end > end ||
            arg.walk_end % page_bytes != 0)
            return false;
        uint64_t previous_end = start;
        for (int i = 0; i < count; ++i) {
            const auto& region = regions[static_cast<size_t>(i)];
            if (region.start < previous_end || region.end <= region.start ||
                region.end > arg.walk_end || region.start % page_bytes != 0 ||
                region.end % page_bytes != 0)
                return false;
            previous_end = region.end;
            const uint64_t kib = (region.end - region.start) / 1024;
            if ((region.categories & PAGE_IS_PRESENT) != 0 &&
                (region.categories & PAGE_IS_PFNZERO) == 0) {
                record.usage.rss_kib += kib;
                // COW pages of a private file VMA are anonymous too; using
                // the VMA pathname here would silently misclassify them.
                if ((region.categories & PAGE_IS_FILE) == 0)
                    record.usage.anonymous_kib += kib;
            }
            if ((region.categories & PAGE_IS_SWAPPED) != 0)
                record.usage.swap_kib += kib;
        }
        start = arg.walk_end;
    }
    return true;
}
#endif

}  // namespace

const char* ProcessMemorySourceName(ProcessMemorySource source) noexcept {
    switch (source) {
        case ProcessMemorySource::kSmaps: return "smaps";
        case ProcessMemorySource::kPagemapScan: return "pagemap-scan";
        case ProcessMemorySource::kUnavailable: return "unavailable";
    }
    return "unavailable";
}

VmaMemoryUsage ProcessMemorySnapshot::RinneTotal() const {
    return Sum({rinne_megaslab, rinne_slab_meta, rinne_handle_table,
                rinne_pin_registry, rinne_pin_tables, rinne_large_regions,
                rinne_large_stacks, rinne_other});
}

VmaMemoryUsage ProcessMemorySnapshot::AxiomMappedTotal() const {
    return Sum({axiom_mmap_large, axiom_memtable_arena,
                axiom_memtable_records, axiom_memtable_aux,
                axiom_reader_buffers, axiom_reader_work,
                axiom_flush_write_buffers,
                axiom_compaction_write_buffers,
                axiom_wal_buffers, axiom_flush_work,
                axiom_compaction_work, axiom_route_scratch,
                axiom_trl_topology,
                axiom_trl_work, axiom_other});
}

VmaMemoryUsage ProcessMemorySnapshot::GlibcArenaTotal() const {
    return Sum({heap, glibc_nonmain_arenas});
}

VmaMemoryUsage ProcessMemorySnapshot::AnonymousOtherTotal() const {
    return Sum({glibc_nonmain_arenas, glibc_nonmain_arena_reservations,
                thread_stack_guards, anonymous_rw_large,
                anonymous_rw_medium, anonymous_rw_small,
                anonymous_read_only, anonymous_executable,
                anonymous_no_access, named_anonymous_other});
}

VmaMemoryUsage ProcessMemorySnapshot::Classified() const {
    return Sum({RinneTotal(), AxiomMappedTotal(), heap,
                glibc_nonmain_arenas,
                glibc_nonmain_arena_reservations, thread_stacks,
                thread_stack_guards, anonymous_rw_large,
                anonymous_rw_medium, anonymous_rw_small,
                anonymous_read_only, anonymous_executable,
                anonymous_no_access, named_anonymous_other,
                file_backed, special});
}

ProcessMemorySnapshot ReadProcessMemorySnapshot() {
    ProcessMemorySnapshot result =
        ReadProcessMemorySnapshotFile("/proc/self/smaps");
    // External capture: no target mallinfo2 counters are available.
    return result;
}

ProcessMemorySnapshot ReadProcessMemoryResidentSnapshot() {
    ProcessMemorySnapshot result;
    result.source = ProcessMemorySource::kPagemapScan;
#if defined(PAGEMAP_SCAN) && defined(PAGE_IS_PFNZERO)
    const long page_value = ::sysconf(_SC_PAGESIZE);
    if (page_value <= 0 || page_value % 1024 != 0) return result;
    const uint64_t page_bytes = static_cast<uint64_t>(page_value);
    std::ifstream maps(diagnostic_proc_root + "/maps");
    if (!maps) return result;
    std::vector<VmaRecord> records;
    std::string line;
    while (std::getline(maps, line)) {
        VmaRecord record;
        if (!ParseHeader(line, record) || record.start % page_bytes != 0 ||
            record.end % page_bytes != 0 ||
            (!records.empty() && record.start < records.back().end))
            return result;
        records.push_back(std::move(record));
    }
    if (maps.bad() || records.empty()) return result;
    maps.close();
    struct PagemapFd {
        int value = ::open((diagnostic_proc_root + "/pagemap").c_str(), O_RDONLY | O_CLOEXEC);
        ~PagemapFd() { if (value >= 0) ::close(value); }
    } pagemap;
    if (pagemap.value < 0) return result;
    for (auto& record : records)
        if (!ReadVmaResidency(pagemap.value, record, page_bytes, result)) return result;
    ClassifyRecords(records, result);
    // External capture: no target mallinfo2 counters are available.
    result.valid = true;
#endif
    return result;
}

ProcessMemorySnapshot ReadProcessMemorySnapshotFile(
    const std::string& smaps_path) {
    ProcessMemorySnapshot result;
    std::ifstream input(smaps_path);
    if (!input) return result;

    std::vector<VmaRecord> records;
    std::string line;
    VmaRecord current;
    bool have_current = false;
    while (std::getline(input, line)) {
        VmaRecord next;
        if (ParseHeader(line, next)) {
            if (have_current) records.push_back(std::move(current));
            current = std::move(next);
            have_current = true;
            continue;
        }
        if (!have_current) continue;
        if (line.rfind("Size:", 0) == 0)
            current.usage.virtual_kib = KibValue(line);
        else if (line.rfind("Rss:", 0) == 0)
            current.usage.rss_kib = KibValue(line);
        else if (line.rfind("Pss:", 0) == 0)
            current.usage.pss_kib = KibValue(line);
        else if (line.rfind("Anonymous:", 0) == 0)
            current.usage.anonymous_kib = KibValue(line);
        else if (line.rfind("Private_Clean:", 0) == 0)
            current.usage.private_clean_kib = KibValue(line);
        else if (line.rfind("Private_Dirty:", 0) == 0)
            current.usage.private_dirty_kib = KibValue(line);
        else if (line.rfind("Shared_Clean:", 0) == 0)
            current.usage.shared_clean_kib = KibValue(line);
        else if (line.rfind("Shared_Dirty:", 0) == 0)
            current.usage.shared_dirty_kib = KibValue(line);
        else if (line.rfind("Swap:", 0) == 0)
            current.usage.swap_kib = KibValue(line);
    }
    if (have_current) records.push_back(std::move(current));
    if (input.bad() || records.empty()) return result;
    ClassifyRecords(records, result);
    result.source = ProcessMemorySource::kSmaps;
    result.full_details_valid = true;
    result.valid = true;
    return result;
}

namespace {

void ClassifyRecords(const std::vector<VmaRecord>& records,
                     ProcessMemorySnapshot& result) {

    std::vector<bool> glibc_arena;
    std::vector<bool> glibc_arena_reservation;
    IdentifyGlibcNonmainArenas(records, glibc_arena,
                               glibc_arena_reservation);

    for (std::size_t i = 0; i < records.size(); ++i) {
        const VmaRecord& vma = records[i];
        result.total += vma.usage;
        VmaMemoryUsage* category = nullptr;

        if (IsNamed(vma.path, "rinne-megaslab"))
            category = &result.rinne_megaslab;
        else if (IsNamed(vma.path, "rinne-slab-meta"))
            category = &result.rinne_slab_meta;
        else if (IsNamed(vma.path, "rinne-handle-table"))
            category = &result.rinne_handle_table;
        else if (IsNamed(vma.path, "rinne-pin-registry"))
            category = &result.rinne_pin_registry;
        else if (IsNamed(vma.path, "rinne-pin-table"))
            category = &result.rinne_pin_tables;
        else if (IsNamed(vma.path, "rinne-large-region"))
            category = &result.rinne_large_regions;
        else if (IsNamed(vma.path, "rinne-large-stack"))
            category = &result.rinne_large_stacks;
        else if (vma.path.rfind("[anon:rinne-", 0) == 0)
            category = &result.rinne_other;
        else if (IsNamed(vma.path, "axiom-mmap-large"))
            category = &result.axiom_mmap_large;
        else if (IsNamed(vma.path, "axiom-memtable-arena"))
            category = &result.axiom_memtable_arena;
        else if (IsNamed(vma.path, "axiom-memtable-records"))
            category = &result.axiom_memtable_records;
        else if (IsNamed(vma.path, "axiom-memtable-aux"))
            category = &result.axiom_memtable_aux;
        else if (IsNamed(vma.path, "axiom-reader-buffer"))
            category = &result.axiom_reader_buffers;
        else if (IsNamed(vma.path, "axiom-reader-work"))
            category = &result.axiom_reader_work;
        else if (IsNamed(vma.path, "axiom-flush-write-buffer"))
            category = &result.axiom_flush_write_buffers;
        else if (IsNamed(vma.path, "axiom-compaction-write-buffer"))
            category = &result.axiom_compaction_write_buffers;
        else if (IsNamed(vma.path, "axiom-wal-buffer"))
            category = &result.axiom_wal_buffers;
        else if (IsNamed(vma.path, "axiom-flush-work"))
            category = &result.axiom_flush_work;
        else if (IsNamed(vma.path, "axiom-compaction-work"))
            category = &result.axiom_compaction_work;
        else if (IsNamed(vma.path, "axiom-route-scratch"))
            category = &result.axiom_route_scratch;
        else if (IsNamed(vma.path, "axiom-trl-topology"))
            category = &result.axiom_trl_topology;
        else if (IsNamed(vma.path, "axiom-trl-work"))
            category = &result.axiom_trl_work;
        else if (vma.path == "[heap]")
            category = &result.heap;
        else if (glibc_arena[i])
            category = &result.glibc_nonmain_arenas;
        else if (glibc_arena_reservation[i])
            category = &result.glibc_nonmain_arena_reservations;
        else if (IsThreadStack(records, i))
            category = &result.thread_stacks;
        else if (IsThreadStackGuard(records, i))
            category = &result.thread_stack_guards;
        else if (vma.path.rfind("[anon:axiom-", 0) == 0)
            category = &result.axiom_other;
        else if (vma.path.rfind("[anon:", 0) == 0)
            category = &result.named_anonymous_other;
        else if (vma.path.empty() && IsNoAccess(vma))
            category = &result.anonymous_no_access;
        else if (vma.path.empty() && vma.permissions.size() >= 3 &&
                 vma.permissions[2] == 'x')
            category = &result.anonymous_executable;
        else if (vma.path.empty() && vma.permissions.size() >= 2 &&
                 vma.permissions[1] == 'w') {
            if (vma.usage.virtual_kib >= 64 * 1024)
                category = &result.anonymous_rw_large;
            else if (vma.usage.virtual_kib >= 1024)
                category = &result.anonymous_rw_medium;
            else
                category = &result.anonymous_rw_small;
        } else if (vma.path.empty())
            category = &result.anonymous_read_only;
        else if (!vma.path.empty() && vma.path.front() == '/')
            category = &result.file_backed;
        else
            category = &result.special;

        *category += vma.usage;
    }
}

}  // namespace

}  // namespace axiom
