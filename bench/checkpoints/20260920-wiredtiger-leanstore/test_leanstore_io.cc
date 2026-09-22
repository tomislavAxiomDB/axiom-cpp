#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "common/utils.h"

namespace {
void Check(bool good, const char* message) {
  if (!good) throw std::runtime_error(message);
}

size_t DescriptorCount() {
  size_t count = 0;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    (void)entry;
    ++count;
  }
  return count;
}

void Transfer(int fd, void* bytes, bool write, uint64_t offset, bool expect_error) {
  io_uring ring{};
  Check(io_uring_queue_init(8, &ring, 0) == 0, "ring creation failed");
  auto* sqe = io_uring_get_sqe(&ring);
  Check(sqe != nullptr, "missing SQE");
  if (write) io_uring_prep_write(sqe, fd, bytes, 4096, offset);
  else io_uring_prep_read(sqe, fd, bytes, 4096, offset);
  io_uring_sqe_set_data64(sqe, 4096);
  bool failed = false;
  try { leanstore::UringSubmit(&ring, 1); }
  catch (const std::exception&) { failed = true; }
  // Failed completion need not be reused: this is a fail-closed engine path.
  io_uring_queue_exit(&ring);
  Check(failed == expect_error, "I/O status was incorrectly accepted/rejected");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Check(argc == 2, "usage: test_leanstore_io NEW_PRIVATE_FILE");
    const int fd = open(argv[1], O_CREAT | O_EXCL | O_RDWR | O_DIRECT | O_CLOEXEC, 0600);
    Check(fd >= 0, "exclusive fixture creation failed");
    auto buffer = leanstore::AlignedPtr<4096>(4096);
    std::fill_n(buffer.get(), 4096, 0x5a);
    Transfer(fd, buffer.get(), true, 0, false);
    Transfer(fd, buffer.get(), false, 0, false);
    Transfer(fd, buffer.get(), false, 4096, true);  // EOF/short read, not success.
    Transfer(-1, buffer.get(), false, 0, true);      // Explicit failed completion.
    const auto descriptors = DescriptorCount();
    for (unsigned i = 0; i < 1000; ++i) {
      Check(leanstore::StorageCapacity(argv[1]) == 4096, "regular-file capacity differs");
    }
    Check(DescriptorCount() == descriptors, "StorageCapacity leaked descriptors");
    Check(close(fd) == 0, "fixture close failed");
    std::cout << "PASS: full/short/failed I/O, regular-file capacity, descriptor lifetime\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
}
