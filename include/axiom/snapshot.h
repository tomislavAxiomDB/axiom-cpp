#pragma once

#include <cstdint>
#include <memory>

namespace axiom {
class Database;

// Copyable reader registration. Copies share one boundary; its final owner
// releases retained history. Handles may be destroyed after Database closes,
// but reads require the Database that created the handle to remain alive.
class Snapshot {
public:
    Snapshot() = default;
    explicit operator bool() const { return bool(registration_); }
    // Exclusive sequence bound; zero represents the empty initial snapshot.
    uint64_t read_before() const { return registration_ ? read_before_ : 0; }
    uint64_t read_time_micros() const { return read_time_micros_; }
private:
    friend class Database;
    // Type-erased ownership keeps engine internals out of public headers.
    std::shared_ptr<const void> registration_;
    uint64_t read_before_ = 0;
    uint64_t read_time_micros_ = 0;
};
} // namespace axiom
