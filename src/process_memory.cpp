#include "process_memory.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace axiom {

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

bool IsThreadStack(const std::vector<VmaRecord>& records, std::size_t index) {
    const VmaRecord& current = records[index];
    if (current.path == "[stack]" || current.path.rfind("[stack:", 0) == 0)
        return true;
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

VmaMemoryUsage Sum(std::initializer_list<VmaMemoryUsage> values) {
    VmaMemoryUsage out;
    for (const auto& value : values) out += value;
    return out;
}

}  // namespace

VmaMemoryUsage ProcessMemorySnapshot::RinneTotal() const {
    return Sum({rinne_megaslab, rinne_slab_meta, rinne_handle_table,
                rinne_pin_registry, rinne_pin_tables, rinne_large_regions,
                rinne_large_stacks, rinne_other});
}

VmaMemoryUsage ProcessMemorySnapshot::AxiomMappedTotal() const {
    return Sum({axiom_mmap_large, axiom_memtable_arena,
                axiom_memtable_records, axiom_reader_buffers, axiom_other});
}

VmaMemoryUsage ProcessMemorySnapshot::Classified() const {
    return Sum({RinneTotal(), AxiomMappedTotal(), heap, thread_stacks,
                other_anonymous, file_backed, special});
}

ProcessMemorySnapshot ReadProcessMemorySnapshot() {
    ProcessMemorySnapshot result;
    std::ifstream input("/proc/self/smaps");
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
    if (records.empty()) return result;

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
        else if (IsNamed(vma.path, "axiom-reader-buffer"))
            category = &result.axiom_reader_buffers;
        else if (vma.path.rfind("[anon:axiom-", 0) == 0)
            category = &result.axiom_other;
        else if (vma.path == "[heap]")
            category = &result.heap;
        else if (IsThreadStack(records, i))
            category = &result.thread_stacks;
        else if (vma.path.empty() || vma.path.rfind("[anon:", 0) == 0)
            category = &result.other_anonymous;
        else if (!vma.path.empty() && vma.path.front() == '/')
            category = &result.file_backed;
        else
            category = &result.special;

        *category += vma.usage;
    }
    result.valid = true;
    return result;
}

}  // namespace axiom
