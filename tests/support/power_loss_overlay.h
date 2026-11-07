#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

// Test executable only: link with --wrap=pwrite,write,fsync,fdatasync.
// Records the durable before-image of every overwritten physical 4 KiB page.
// Reads see real writes; successful sync discards before-images. At a selected
// dirty sync boundary, restore all/a subset/a torn page and exit without Close.
// Restricted to existing files: this does not emulate namespace persistence,
// io_uring writes, mmap writes, truncate, or an actual device power failure.
namespace power_loss {
void Arm(const std::filesystem::path& root, const std::string& mode,
         unsigned dirty_sync_boundary, uint64_t seed, int receipt_fd,
         bool require_data_loss = false);
// Test-only logical-file wrappers label the physical writes of an SST. The
// default WAL/registry tests retain their original unfiltered sync boundaries.
class DataWriteScope {
public:
    explicit DataWriteScope(bool data);
    ~DataWriteScope();
    DataWriteScope(const DataWriteScope&) = delete;
    DataWriteScope& operator=(const DataWriteScope&) = delete;
private:
    bool previous_;
};
}
