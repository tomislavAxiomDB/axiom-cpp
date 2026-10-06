#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <system_error>

namespace axiom {

// One allocator per open database, under the same exclusive database ownership
// as the existing BucketIdAllocator. Numeric reservations consume no data or
// memory capacity. Zero denotes a legacy run with recyclable pathnames.
class FileNumberAllocator {
public:
    static constexpr const char* kStateFile = "file-numbers.meta";
    static constexpr uint64_t kReservationSize = 1024;

    // recovered_minimum is one past every modern physical identity discovered
    // at open, including orphan outputs. Missing/older state then rejects open
    // rather than guessing a number that may still name a retained incarnation.
    explicit FileNumberAllocator(std::string directory,
                                 uint64_t recovered_minimum = 1);
    FileNumberAllocator(const FileNumberAllocator&) = delete;
    FileNumberAllocator& operator=(const FileNumberAllocator&) = delete;

    // Zero + error on failure. A failed persistence boundary is sticky until
    // reopen; no caller may create/publish files using a failed allocation.
    uint64_t Allocate(std::error_code& error);
    // Startup-only validation after loading metadata-only runs. Call before
    // producers begin; the constructor's name scan cannot see runs with no SST.
    std::error_code ValidateRecoveredMinimum(uint64_t minimum);

private:
    std::error_code Reserve(uint64_t next_before);
    std::string directory_;
    std::mutex mutex_;
    uint64_t next_ = 1;
    uint64_t reserved_before_ = 1;
    std::error_code failure_;
};

} // namespace axiom
