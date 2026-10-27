#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace axiom {

// Recovery proof, not a replay cursor. The caller may advance this exclusive
// bound only after all completed writes below it have durable SST coverage.
class WalFlushCoverage {
public:
    struct TailRepair {
        std::string path;
        uint64_t original_bytes = 0, valid_bytes = 0;
    };
    static constexpr const char* kStateFile = "wal-flush-coverage.meta";
    explicit WalFlushCoverage(std::string directory);
    uint64_t recovered_before() const { return covered_before_; } // startup only
    void Publish(uint64_t before);
    // Read-only: validate ALL logs before any recovery cleanup can mutate them.
    std::vector<std::string> ValidateRetainedLogs(size_t read_buffer_bytes,
        std::vector<std::string>* replay = nullptr, size_t maximum_payload = 0,
        TailRepair* repair = nullptr) const;
    // Only after successful validation of every WAL and other recovery state.
    // A failed repair must not permit replay, retirement or a successful Open.
    void RepairTail(const TailRepair& repair) const;
    void RetireCoveredLogs(const std::vector<std::string>& logs) const;

private:
    std::string directory_;
    uint64_t covered_before_ = 0;
    std::mutex mutex_;
};

} // namespace axiom
