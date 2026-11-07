#include "bucket_id_allocator.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdlib>

namespace {

void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        std::string pattern = (std::filesystem::temp_directory_path() /
                               "axiom-recovered-l0-XXXXXX").string();
        char* made = ::mkdtemp(pattern.data());
        if (!made) throw std::runtime_error("mkdtemp failed");
        path = made;
    }
    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

using Files = std::map<std::string, std::string>;
Files SnapshotFiles(const std::filesystem::path& directory) {
    Files result;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        std::ifstream in(item.path(), std::ios::binary);
        Require(bool(in), "cannot read fixture artifact");
        result.emplace(item.path().filename().string(),
                       std::string(std::istreambuf_iterator<char>(in), {}));
    }
    return result;
}

void WriteFile(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out << bytes;
    out.close();
    Require(bool(out), "cannot write fixture artifact");
}

void AddRun(const std::filesystem::path& directory, uint32_t id,
            uint64_t generation, uint32_t slot, uint32_t span,
            uint64_t sequence) {
    const std::string bucket = "bucket-" + std::to_string(id);
    WriteFile(directory / (bucket + "-" + std::to_string(sequence) + "-" +
              std::to_string(sequence + 9) + ".marker"), "");
    WriteFile(directory / (bucket + ".l0gen"),
              std::to_string(generation) + " " + std::to_string(slot) + " " +
              std::to_string(span) + "\n");
    // Allocator recovery checks the existence of the metadata commit point;
    // this unit deliberately does not construct or parse SST payloads.
    WriteFile(directory / (bucket + ".vpmeta"), "unchanged metadata\n");
}

axiom::BucketIdAllocator Allocator(const std::filesystem::path& directory) {
    return axiom::BucketIdAllocator(directory.string(), 40,
                                   {{0, 31}, {32, 40}});
}

bool SameRuns(const std::vector<axiom::BucketIdAllocator::TierRun>& a,
              const std::vector<axiom::BucketIdAllocator::TierRun>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].min_seq != b[i].min_seq ||
            a[i].max_seq != b[i].max_seq ||
            a[i].generation_seq != b[i].generation_seq ||
            a[i].generation_slot != b[i].generation_slot ||
            a[i].generation_span != b[i].generation_span) return false;
    }
    return true;
}

void CheckClosed(const std::vector<axiom::BucketIdAllocator::TierRun>& runs,
                 uint64_t generation) {
    uint32_t next = 0;
    size_t count = 0;
    for (const auto& run : runs) {
        if (run.generation_seq != generation) continue;
        Require(run.generation_slot == next && run.generation_span > 0,
                "closed cohort has a gap or overlap");
        next += run.generation_span;
        ++count;
    }
    Require(count > 0 && next == 8, "closed cohort is not complete");
}

void CheckPartialRecovery() {
    TempDirectory directory;
    // Exact failure shape: the oldest generation lost a retired prefix.
    AddRun(directory.path, 3, 4, 3, 1, 100);
    AddRun(directory.path, 4, 4, 4, 1, 120);
    AddRun(directory.path, 7, 4, 7, 1, 140);
    // Coalesced spans, an internal hole, and a surviving final slot.
    AddRun(directory.path, 8, 5, 0, 2, 200);
    AddRun(directory.path, 9, 5, 3, 2, 220);
    AddRun(directory.path, 10, 5, 7, 1, 240);
    const Files durable = SnapshotFiles(directory.path);
    auto allocator = Allocator(directory.path);
    std::error_code ec;
    Require(allocator.Load(ec) && !ec, "load partial fixture failed");
    const auto original = allocator.GetCompleteRunsInTier(0);
    Require(allocator.CloseRecoveredL0Cohorts(8, 4, ec) && !ec,
            "partial recovery was refused");
    const auto closed = allocator.GetCompleteRunsInTier(0);
    Require(closed.size() == original.size(), "normalization created a run");
    CheckClosed(closed, 4);
    CheckClosed(closed, 5);
    for (size_t i = 0; i < closed.size(); ++i) {
        Require(closed[i].id == original[i].id &&
                closed[i].generation_seq == original[i].generation_seq &&
                closed[i].min_seq == original[i].min_seq &&
                closed[i].max_seq == original[i].max_seq,
                "normalization changed age, identity, or input order");
    }
    Require(allocator.GetPhysicalRunCountInTier(0) == 6 &&
            allocator.GetLogicalRunCountInTier(0) == 16 &&
            allocator.NextL0SetOrdinal(8) == 48,
            "closed cohort accounting or next boundary is wrong");
    Require(SnapshotFiles(directory.path) == durable,
            "normalization rewrote durable identities");
    {
        auto reopened = Allocator(directory.path);
        Require(reopened.Load(ec) && !ec &&
                reopened.CloseRecoveredL0Cohorts(8, 4, ec) && !ec &&
                SameRuns(closed, reopened.GetCompleteRunsInTier(0)),
                "recovery derivation is not repeatable");
    }
    Require(allocator.CloseRecoveredL0Cohorts(8, 4, ec) && !ec &&
            SameRuns(closed, allocator.GetCompleteRunsInTier(0)),
            "normalization is not idempotent");
    // Empty generation6 is writable, including concurrent/incomplete siblings.
    const std::string first = allocator.AllocateForL0(300, 309, 6, 0, 1, 8, 4, ec);
    Require(!first.empty() && !ec, "next free physical generation refused");
    const std::string second = allocator.AllocateForL0(310, 319, 6, 1, 1, 8, 4, ec);
    Require(!second.empty() && !ec && first != second,
            "same-generation pending publication was blocked");
    // Occupy the final range. Generation8 can use neither its preferred
    // generation4 range nor any other range until a whole cohort retires.
    Require(!allocator.AllocateForL0(320, 329, 7, 0, 1, 8, 4, ec).empty() && !ec,
            "last free physical generation refused");
    Require(allocator.AllocateForL0(400, 409, 8, 0, 1, 8, 4, ec).empty() &&
            ec == std::errc::resource_unavailable_try_again,
            "wrap admission mixed two generations");
    Require(allocator.RemoveRun(3, ec) && !ec, "remove first old run failed");
    Require(allocator.AllocateForL0(400, 409, 8, 0, 1, 8, 4, ec).empty() &&
            ec == std::errc::resource_unavailable_try_again,
            "partial physical retirement opened the new generation");
    Require(allocator.RemoveRun(4, ec) && allocator.RemoveRun(7, ec) && !ec,
            "remove old cohort failed");
    Require(!allocator.AllocateForL0(400, 409, 8, 0, 1, 8, 4, ec).empty() && !ec,
            "fully retired physical range did not reopen");
}

void CheckFreeRangeBinding() {
    TempDirectory directory;
    auto allocator = Allocator(directory.path);
    std::error_code ec;
    Require(allocator.Load(ec) && !ec, "load binding fixture failed");
    const auto allocate = [&](uint64_t generation, uint32_t slot) {
        const auto name = allocator.AllocateForL0(100 + generation * 10 + slot,
            100 + generation * 10 + slot, generation, slot, 1, 8, 4, ec);
        Require(!name.empty() && !ec, "free physical range was not admitted");
        return allocator.ParseBucketId(name);
    };
    const uint32_t held = allocate(0, 0); // Unpublished import owns physical0.
    Require(held < 8, "preferred placement changed without contention");
    const uint32_t first = allocate(4, 0), sibling = allocate(4, 1);
    Require(first >= 8 && first < 16 && sibling >= 8 && sibling < 16 && first != sibling,
            "fallback or incomplete sibling binding is incorrect");
    const uint32_t displaced = allocate(5, 0);
    Require(displaced >= 16 && displaced < 24,
            "another age entered a partially occupied fallback range");
    Require(!allocator.CloseSealedL0Cohort(4, 8, 4, ec) && !ec,
            "pending fallback cohort closed before publication");
    allocator.NotifyL0Complete(first); allocator.NotifyL0Complete(sibling);
    Require(allocator.CloseSealedL0Cohort(4, 8, 4, ec) && !ec,
            "fallback cohort did not close using its actual physical range");
    CheckClosed(allocator.GetCompleteRunsInTier(0), 4);
    Require(allocator.RemoveRun(first, ec) && !ec, "partial fallback retirement failed");
    const uint32_t last_range = allocate(9, 0);
    Require(last_range >= 24 && last_range < 32,
            "partially retired fallback range admitted a different age");
    Require(allocator.AllocateForL0(300, 300, 12, 0, 1, 8, 4, ec).empty() &&
            ec == std::errc::resource_unavailable_try_again,
            "full physical geometry admitted an extra generation");
    Require(allocator.RemoveRun(sibling, ec) && !ec, "final fallback retirement failed");
    const uint32_t recycled = allocate(12, 0);
    Require(recycled >= 8 && recycled < 16,
            "independent writes could not recycle a range around the held import");
    Require(allocator.GetPhysicalRunCountInTier(0) == 4,
            "fallback added physical capacity");
}

void CheckNonModuloRecovery(bool split) {
    TempDirectory directory;
    AddRun(directory.path, 3, 12, 2, 1, 100);
    AddRun(directory.path, 8, split ? 12 : 16, 4, 1, 200);
    AddRun(directory.path, 15, split ? 12 : 16, 7, 1, 220);
    const Files durable = SnapshotFiles(directory.path);
    auto allocator = Allocator(directory.path);
    std::error_code ec;
    Require(allocator.Load(ec) && !ec, "load non-modulo fixture failed");
    const auto original = allocator.GetCompleteRunsInTier(0);
    const bool closed = allocator.CloseRecoveredL0Cohorts(8, 4, ec);
    if (split) {
        Require(!closed && ec == std::errc::state_not_recoverable &&
                SameRuns(original, allocator.GetCompleteRunsInTier(0)),
                "one logical age split across physical ranges was accepted or mutated");
        Require(!allocator.CloseSealedL0Cohort(12, 8, 4, ec) &&
                ec == std::errc::state_not_recoverable,
                "runtime closure accepted a split logical age");
    } else {
        Require(closed && !ec, "valid non-modulo binding was refused on recovery");
        const auto runs = allocator.GetCompleteRunsInTier(0);
        CheckClosed(runs, 12); CheckClosed(runs, 16);
        Require(allocator.NextL0SetOrdinal(8) == 136,
                "next age followed physical placement instead of logical identity");
        auto reopened = Allocator(directory.path);
        Require(reopened.Load(ec) && reopened.CloseRecoveredL0Cohorts(8, 4, ec) &&
                !ec && SameRuns(runs, reopened.GetCompleteRunsInTier(0)),
                "non-modulo recovery is not repeatable");
    }
    Require(SnapshotFiles(directory.path) == durable,
            "binding recovery changed durable identities");
}

void CheckRefusal(bool mixed) {
    TempDirectory directory;
    if (mixed) {
        // Old X, intermediate newer X, then an unrelated Y in wrapped gen8.
        // Combining gen4+8 would give old X a falsely new whole-run recency.
        AddRun(directory.path, 3, 4, 3, 1, 100);
        AddRun(directory.path, 8, 5, 0, 1, 200);
        AddRun(directory.path, 0, 8, 0, 1, 300);
    } else {
        AddRun(directory.path, 0, 0, 0, 2, 100);
        AddRun(directory.path, 1, 0, 1, 1, 200); // overlapping original spans
    }
    auto allocator = Allocator(directory.path);
    std::error_code ec;
    Require(allocator.Load(ec) && !ec, "load refusal fixture failed");
    const Files durable = SnapshotFiles(directory.path);
    const auto original = allocator.GetCompleteRunsInTier(0);
    Require(!allocator.CloseRecoveredL0Cohorts(8, 4, ec) &&
            ec == std::errc::state_not_recoverable,
            "unsafe recovery cohort was admitted");
    Require(SameRuns(original, allocator.GetCompleteRunsInTier(0)) &&
            SnapshotFiles(directory.path) == durable,
            "failed normalization changed memory or durable state");
}

void CheckLimits() {
    TempDirectory directory;
    auto empty = Allocator(directory.path);
    std::error_code ec;
    Require(empty.Load(ec) && empty.CloseRecoveredL0Cohorts(8, 4, ec) &&
            empty.NextL0SetOrdinal(8) == 0, "empty startup changed");
    Require(!empty.CloseRecoveredL0Cohorts(0, 4, ec) &&
            ec == std::errc::invalid_argument, "zero geometry was admitted");
    AddRun(directory.path, 24, UINT64_MAX / 8, 0, 1, 100);
    auto exhausted = Allocator(directory.path);
    Require(exhausted.Load(ec) && !ec, "load limit fixture failed");
    Require(!exhausted.CloseRecoveredL0Cohorts(8, 4, ec) &&
            ec == std::errc::state_not_recoverable,
            "unrepresentable next ordinal was admitted");
}

}  // namespace

int main() {
    try {
        CheckPartialRecovery();
        CheckFreeRangeBinding();
        CheckNonModuloRecovery(false);
        CheckNonModuloRecovery(true);
        CheckRefusal(true);
        CheckRefusal(false);
        CheckLimits();
        std::cout << "recovered L0 cohort tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
