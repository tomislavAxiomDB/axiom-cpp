#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace axiom::server {

enum class Command : size_t {
    OpenSession, CloseSession, BeginTransaction, TransactionGet, TransactionWrite,
    TransactionScan, CommitTransaction, AbortTransaction, Get, Put, Delete,
    DeleteRange, Write, MultiGet, Scan, Health, Metrics,
    ListNamespaces, CreateNamespace, DropNamespace, Count
};
const char* CommandName(Command) noexcept;

// Fixed per-command counters only: no user labels, keys or request histories.
// Buckets hold disjoint counts; collection derives cumulative buckets and their
// count from the same sample. Other counters are independently sampled.
class OperationMetrics {
public:
    using Completed = void (*)(void*, Command, uint64_t, bool, bool) noexcept;
    // The optional observer and its owner must outlive all callers. The service
    // uses this for slow-request logging, after updating bounded counters.
    explicit OperationMetrics(Completed completed = nullptr, void* owner = nullptr) noexcept
        : completed_(completed), owner_(owner) {}
    void Record(Command, uint64_t elapsed_ns, bool transport_failure, bool engine_failure) noexcept;
    void AppendPrometheus(std::string*) const;
private:
    struct Counters {
        std::array<std::atomic<uint64_t>, 10> buckets{};
        std::atomic<uint64_t> elapsed_ns{0}, transport_failures{0}, engine_failures{0};
    };
    std::array<Counters, static_cast<size_t>(Command::Count)> commands_{};
    const Completed completed_;
    void* const owner_;
};

class OperationTimer {
public:
    OperationTimer(OperationMetrics& metrics, Command command) noexcept
        : metrics_(metrics), command_(command), started_(Clock::now()) {}
    OperationTimer(const OperationTimer&) = delete;
    OperationTimer& operator=(const OperationTimer&) = delete;
    ~OperationTimer() {
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started_).count();
        metrics_.Record(command_, elapsed > 0 ? static_cast<uint64_t>(elapsed) : 0,
                        transport_failure_, engine_failure_);
    }
    void Finish(bool transport_success, bool engine_failure = false) noexcept {
        transport_failure_ = !transport_success; engine_failure_ = engine_failure;
    }
private:
    using Clock = std::chrono::steady_clock;
    OperationMetrics& metrics_;
    Command command_;
    Clock::time_point started_;
    bool transport_failure_ = true, engine_failure_ = false;
};

} // namespace axiom::server
