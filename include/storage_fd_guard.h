#pragma once

#include "storage_io.h"

namespace axiom::detail {
// Borrow an fd variable whose rollover/explicit close clears it to -1. Declare
// before its async writer, so exception unwinding drains I/O before closing it.
class StorageFdGuard {
public:
    explicit StorageFdGuard(int& fd) noexcept : fd_(fd) {}
    ~StorageFdGuard() { if (fd_ >= 0) storage::close(fd_); }
    StorageFdGuard(const StorageFdGuard&) = delete;
    StorageFdGuard& operator=(const StorageFdGuard&) = delete;
private:
    int& fd_;
};
}  // namespace axiom::detail
