#include "storage_io.h"
#include "compaction_read_pipeline.h"
#include "uring_read.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace io = axiom::storage;
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::string("check failed: ") + #x + " line " + std::to_string(__LINE__) + " errno " + std::to_string(errno)); } while (0)
constexpr size_t MiB = 1u << 20;

// Test-only linker interposition: prove a blocked physical write cannot hold
// up another producer of the SAME logical file. No production hot-path hook.
std::atomic<int> block_fd{-1};
std::atomic<off_t> block_offset{-1};
std::atomic<bool> blocked{false}, release_write{false};
std::atomic<int> fail_write_fd{-1}, count_read_fd{-1};
std::atomic<off_t> fail_write_offset{-1};
std::atomic<bool> fail_write_after_io{false};
std::atomic<uint64_t> physical_reads{0};
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_pread(int fd, void* data, size_t size, off_t at) {
    if (fd == count_read_fd.load()) ++physical_reads;
    return __real_pread(fd, data, size, at);
}
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t at) {
    if (fd == block_fd.load() && at == block_offset.load()) {
        blocked = true;
        while (!release_write.load()) std::this_thread::yield();
    }
    if (fd == fail_write_fd.load() && at == fail_write_offset.load() &&
        fail_write_after_io.exchange(false)) {
        // Failed writes may have changed physical bytes. A subsequent RMW must
        // read those bytes rather than resurrect a previously successful tail.
        const auto result = __real_pwrite(fd, data, size, at);
        if (result < 0) return result;
        errno = EIO; return -1;
    }
    return __real_pwrite(fd, data, size, at);
}
template<class F> bool WaitFor(F ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!ready() && std::chrono::steady_clock::now() < until) std::this_thread::yield();
    return ready();
}
struct Buffer {
    explicit Buffer(size_t n) : size(n) { CHECK(posix_memalign(&memory, 4096, n) == 0); }
    ~Buffer() { std::free(memory); }
    char* data() { return static_cast<char*>(memory); }
    void* memory = nullptr;
    size_t size;
};

void CountReads(int fd) {
    io::ReadExtent extent; CHECK(io::MapRead(fd, 0, 4096, extent));
    CHECK(extent.fd >= 0); count_read_fd = extent.fd; physical_reads = 0;
}
void CheckBytes(int fd, const std::vector<char>& expected) {
    struct stat st{}; CHECK(io::fstat(fd, &st) == 0);
    CHECK(uint64_t(st.st_size) == expected.size());
    std::vector<char> got(expected.size());
    CHECK(io::pread(fd, got.data(), got.size(), 0) == ssize_t(got.size()));
    CHECK(got == expected);
}
void FailNextWrite(int fd, off_t offset) {
    io::ReadExtent extent; CHECK(io::MapRead(fd, offset, 1, extent));
    CHECK(extent.bytes == 1 && !extent.zero);
    fail_write_fd = extent.fd; fail_write_offset = extent.offset - extent.offset % 4096;
    fail_write_after_io = true;
}

void WriteTailAppend(io::Mount& mount, const std::string& root) {
    const auto path = root + "/write-tail-append";
    int fd = io::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(fd >= 0);
    CountReads(fd);
    std::vector<char> expected(8, 'H');
    CHECK(io::write(fd, expected.data(), expected.size()) == 8);
    const int duplicate = io::dup(fd); CHECK(duplicate >= 0);
    const size_t sizes[]{65549, 4199, 65536, 1023, 4096, 177};
    for (unsigned i = 0; i < 96; ++i) {
        std::vector<char> payload(sizes[i % 6], char(i + 1));
        const int destination = i % 2 ? fd : duplicate;
        CHECK(io::write(destination, payload.data(), payload.size()) == ssize_t(payload.size()));
        expected.insert(expected.end(), payload.begin(), payload.end());
        CHECK(physical_reads.load() == 0);
        CHECK(io::lseek(fd, 0, SEEK_CUR) == off_t(expected.size()));
        if (i % 13 == 0) CHECK(io::fsync(duplicate) == 0);
    }
    CHECK(expected.size() > 2 * MiB);
    CHECK(mount.stats().write_tail_bytes == 4096); // dup is not another carry
    CheckBytes(fd, expected);
    CHECK(physical_reads.load() > 0); // ordinary reads still hit the backing fd
    CHECK(io::close(fd) == 0 && mount.stats().write_tail_bytes == 4096);
    CHECK(io::close(duplicate) == 0 && mount.stats().write_tail_bytes == 0);
    fd = io::open(path.c_str(), O_RDWR | O_APPEND); CHECK(fd >= 0);
    const auto expected_cold_reads = expected.size() % 4096 ? 1 : 0;
    CountReads(fd);
    CHECK(io::pwrite(fd, "append", 6, 0) == 6); // O_APPEND ignores explicit offset
    CHECK(physical_reads.load() == uint64_t(expected_cold_reads));
    expected.insert(expected.end(), {'a', 'p', 'p', 'e', 'n', 'd'});
    const auto before = physical_reads.load();
    CHECK(io::write(fd, "again", 5) == 5);
    CHECK(physical_reads.load() == before);
    expected.insert(expected.end(), {'a', 'g', 'a', 'i', 'n'});
    CHECK(io::fsync(fd) == 0); CheckBytes(fd, expected);
    CHECK(io::close(fd) == 0); CHECK(io::unlink(path.c_str()) == 0);
    mount.sync(); count_read_fd = -1;
    CHECK(mount.stats().write_tail_bytes == 0);
    std::cout << "PASS write-through WAL-shape appends: zero physical RMW reads across dup and extents; cold reopen reads once\n";
}

void WriteTailInvalidation(io::Mount& mount, const std::string& root) {
    const auto path = root + "/write-tail-invalidation";
    const int a = io::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(a >= 0);
    const int b = io::open(path.c_str(), O_RDWR); CHECK(b >= 0);
    std::vector<char> expected(1536, 'a');
    CHECK(io::write(a, expected.data(), expected.size()) == ssize_t(expected.size()));
    CountReads(a);
    CHECK(io::pwrite(b, "OTHER", 5, 100) == 5);
    std::memcpy(expected.data() + 100, "OTHER", 5);
    CHECK(physical_reads.load() == 1);
    CHECK(io::pwrite(a, "MORE", 4, 700) == 4);
    std::memcpy(expected.data() + 700, "MORE", 4);
    CHECK(physical_reads.load() == 2); // another description invalidated a
    CHECK(io::pwrite(a, "OWN", 3, 800) == 3);
    std::memcpy(expected.data() + 800, "OWN", 3);
    CHECK(physical_reads.load() == 2); // same description can carry its page
    CheckBytes(a, expected);

    Buffer page(4096); std::memset(page.data(), 'K', page.size);
    CountReads(a);
    CHECK(io::pwrite(b, page.data(), page.size, 0) == 4096); // shared aligned gate
    expected.assign(4096, 'K'); CHECK(physical_reads.load() == 0);
    CHECK(io::pwrite(a, "AFTER", 5, 2011) == 5);
    std::memcpy(expected.data() + 2011, "AFTER", 5);
    CHECK(physical_reads.load() == 1);

    // Failed ALIGNED overwrite on another description must invalidate before
    // its I/O, not only after success. It really writes Z before reporting EIO.
    std::memset(page.data(), 'Z', page.size); FailNextWrite(b, 0); CountReads(a);
    CHECK(io::pwrite(b, page.data(), page.size, 0) == -1 && errno == EIO);
    CHECK(!fail_write_after_io.load()); expected.assign(4096, 'Z');
    CHECK(io::pwrite(a, "SAFE", 4, 17) == 4);
    std::memcpy(expected.data() + 17, "SAFE", 4);
    CHECK(physical_reads.load() == 1); CheckBytes(a, expected);

    // A failed RMW on the SAME description must not leave its promoted epoch
    // attached to old bytes, either. The next successful RMW rereads the page.
    FailNextWrite(a, 1024); CountReads(a);
    CHECK(io::pwrite(a, "CHANGED", 7, 1024) == -1 && errno == EIO);
    std::memcpy(expected.data() + 1024, "CHANGED", 7);
    CHECK(physical_reads.load() == 0 && !fail_write_after_io.load());
    CHECK(io::pwrite(a, "NEXT", 4, 77) == 4);
    std::memcpy(expected.data() + 77, "NEXT", 4);
    CHECK(physical_reads.load() == 1); CheckBytes(a, expected);

    // Truncate can fail after zeroing the physical tail but before changing
    // logical size. Both that failed path and ordinary shrink/grow invalidate.
    FailNextWrite(b, 0);
    CHECK(io::ftruncate(b, 777) == -1 && errno == EIO);
    std::fill(expected.begin() + 777, expected.end(), 0);
    CountReads(a);
    CHECK(io::pwrite(a, "AFTER-TRUNCATE", 14, 99) == 14);
    std::memcpy(expected.data() + 99, "AFTER-TRUNCATE", 14);
    CHECK(physical_reads.load() == 1); CheckBytes(a, expected);
    CHECK(io::ftruncate(b, 777) == 0); expected.resize(777);
    CHECK(io::ftruncate(b, 3000) == 0); expected.resize(3000, 0);
    CountReads(a);
    CHECK(io::pwrite(a, "GROW", 4, 2900) == 4);
    std::memcpy(expected.data() + 2900, "GROW", 4);
    CHECK(physical_reads.load() == 1); CheckBytes(a, expected);
    CHECK(io::ftruncate(b, 3000) == 0); // even no-size-change path invalidates
    CountReads(a);
    CHECK(io::pwrite(a, "SAME", 4, 1500) == 4);
    std::memcpy(expected.data() + 1500, "SAME", 4);
    CHECK(physical_reads.load() == 1); CheckBytes(a, expected);
    const int truncating = io::open(path.c_str(), O_RDWR | O_TRUNC); CHECK(truncating >= 0);
    expected.assign(1056, 0); std::fill(expected.begin() + 1024, expected.end(), 'N');
    CountReads(a);
    CHECK(io::pwrite(a, expected.data() + 1024, 32, 1024) == 32);
    CHECK(physical_reads.load() == 0); CheckBytes(a, expected);
    CHECK(io::close(truncating) == 0 && io::close(a) == 0 && io::close(b) == 0);
    CHECK(io::unlink(path.c_str()) == 0); mount.sync(); count_read_fd = -1; fail_write_fd = -1;
    CHECK(mount.stats().write_tail_bytes == 0);
    std::cout << "PASS tail invalidation: other descriptors, aligned writes, physical EIO, truncate/shrink/regrowth\n";
}

void WriteTailBudget(io::Mount& mount, const std::string& root) {
    const auto path = root + "/write-tail-budget";
    CHECK(mount.stats().write_tail_bytes == 0);
    std::vector<int> descriptors;
    for (unsigned i = 0; i < 257; ++i) {
        const int fd = io::open(path.c_str(), O_CREAT | O_RDWR); CHECK(fd >= 0);
        CHECK(io::pwrite(fd, "BUDGET", 6, 0) == 6);
        descriptors.push_back(fd);
        CHECK(mount.stats().write_tail_bytes == std::min<size_t>(i + 1, 256) * 4096);
    }
    const int overflow = descriptors.back(); CountReads(overflow);
    CHECK(io::pwrite(overflow, "FALLBACK", 8, 0) == 8);
    CHECK(physical_reads.load() == 1); // budget exhaustion is not a write error
    const int duplicate = io::dup(descriptors.front()); CHECK(duplicate >= 0);
    CHECK(io::close(descriptors.front()) == 0); descriptors.front() = -1;
    CHECK(mount.stats().write_tail_bytes == MiB);
    CHECK(io::close(duplicate) == 0 && mount.stats().write_tail_bytes == MiB - 4096);
    CountReads(overflow);
    CHECK(io::pwrite(overflow, "RECLAIM", 7, 0) == 7);
    CHECK(physical_reads.load() == 1 && mount.stats().write_tail_bytes == MiB);
    CHECK(io::pwrite(overflow, "CARRY", 5, 0) == 5);
    CHECK(physical_reads.load() == 1);
    for (int fd : descriptors) if (fd >= 0) CHECK(io::close(fd) == 0);
    CHECK(mount.stats().write_tail_bytes == 0);
    CHECK(io::unlink(path.c_str()) == 0); mount.sync(); count_read_fd = -1;
    std::cout << "PASS global 1MiB write-tail payload bound, RMW fallback, dup lifetime and budget reclamation\n";
}

void RequireRawUnitFixture(const std::string& backing) {
    // Mount::Load rotates the catalog. Check the fixture size read-only first,
    // before even that metadata write, so the rollover/exhaustion test cannot
    // accidentally operate on a normal full-sized benchmark pool.
    const int fd = ::open(backing.c_str(), O_RDONLY | O_DIRECT | O_CLOEXEC | O_NOFOLLOW);
    CHECK(fd >= 0);
    struct stat st{}; CHECK(::fstat(fd, &st) == 0); CHECK(S_ISBLK(st.st_mode));
    Buffer header(4096);
    CHECK(::pread(fd, header.data(), header.size, 0) == ssize_t(header.size));
    CHECK(::close(fd) == 0);
    auto word = [&](size_t offset) {
        uint64_t result = 0;
        for (unsigned i = 0; i < 8; ++i)
            result |= uint64_t(static_cast<unsigned char>(header.data()[offset + i])) << (8 * i);
        return result;
    };
    if (word(0) != 0x314c4f4f504d5841ull || word(8) != 2 || word(16) != 128 * MiB)
        throw std::invalid_argument("raw storage unit test requires an explicitly formatted 128 MiB version-2 pool");
}

uint64_t BackingDigest(const std::string& backing) {
    const int fd = ::open(backing.c_str(), O_RDONLY | O_DIRECT | O_CLOEXEC | O_NOFOLLOW);
    CHECK(fd >= 0);
    struct stat st{}; CHECK(::fstat(fd, &st) == 0); CHECK(S_ISREG(st.st_mode));
    Buffer buffer(MiB);
    uint64_t hash = 14695981039346656037ull;
    for (off_t at = 0; at < st.st_size;) {
        const size_t count = std::min<uint64_t>(buffer.size, st.st_size - at);
        const ssize_t got = ::pread(fd, buffer.data(), count, at);
        if (got < 0 && errno == EINTR) continue;
        CHECK(got == ssize_t(count));
        for (size_t i = 0; i < count; ++i) {
            hash ^= static_cast<unsigned char>(buffer.data()[i]); hash *= 1099511628211ull;
        }
        at += got;
    }
    CHECK(::close(fd) == 0);
    return hash;
}

void RejectFileCapacity(const std::string& backing) {
    const auto bytes = fs::file_size(backing), before = BackingDigest(backing);
    bool refused = false;
    try {
        io::FormatExisting({io::Backend::PrewrittenFile, backing},
                           fs::canonical(backing).string(), 128 * MiB);
    } catch (const std::system_error& e) { refused = e.code().value() == EINVAL; }
    CHECK(refused);
    CHECK(fs::file_size(backing) == bytes && BackingDigest(backing) == before);
    std::cout << "PASS raw capacity rejected for file mode without changing existing pool bytes\n";
}

void ParallelSparse(const std::string& root) {
    const auto path = root + "/parallel-sparse";
    const int fd = io::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(fd >= 0);
    CHECK(io::ftruncate(fd, 8 * MiB) == 0);
    io::ReadExtent extent; CHECK(io::MapRead(fd, 0, 4096, extent)); CHECK(extent.zero);
    Buffer a(4096), b(4096), got(8 * MiB);
    std::memset(a.data(), 'A', a.size); std::memset(b.data(), 'B', b.size);
    blocked = false; release_write = false;
    block_offset = extent.offset; block_fd = extent.fd;
    std::atomic<ssize_t> first{-1}, second{-1}; std::atomic<bool> second_done{false};
    std::thread slow([&] { first = io::pwrite(fd, a.data(), a.size, 0); });
    const bool first_blocked = WaitFor([] { return blocked.load(); });
    std::thread independent([&] {
        second = io::pwrite(fd, b.data(), b.size, 4 * MiB);
        second_done = true;
    });
    const bool progressed = WaitFor([&] { return second_done.load(); });
    release_write = true; slow.join(); independent.join(); block_fd = -1;
    CHECK(first_blocked && progressed && first == 4096 && second == 4096);
    // Finish pages out of order, at both ends of an allocation and across one.
    CHECK(io::pwrite(fd, b.data(), 4096, MiB - 4096) == 4096);
    CHECK(io::pwrite(fd, a.data(), 4096, MiB) == 4096);
    CHECK(io::fsync(fd) == 0);
    std::vector<char> expected(got.size, 0);
    std::memcpy(expected.data(), a.data(), a.size);
    std::memcpy(expected.data() + 4 * MiB, b.data(), b.size);
    std::memcpy(expected.data() + MiB - 4096, b.data(), b.size);
    std::memcpy(expected.data() + MiB, a.data(), a.size);
    CHECK(io::pread(fd, got.data(), got.size, 0) == ssize_t(got.size));
    CHECK(std::memcmp(expected.data(), got.data(), got.size) == 0);
    std::memset(got.data(), 0x5a, got.size);
    axiom::UringRead::Request request{fd, got.data(), got.size, 0, -1};
    axiom::UringRead::PreadBatch(&request, 1);
    CHECK(request.result == ssize_t(got.size));
    CHECK(std::memcmp(expected.data(), got.data(), got.size) == 0);
    {
        axiom::CompactionReadPipeline pipeline(4); CHECK(pipeline.available());
        std::memset(got.data(), 0x5a, got.size);
        const auto token = pipeline.Submit(fd, got.data(), got.size, 0); CHECK(token);
        CHECK(pipeline.Wait(token) == ssize_t(got.size));
        CHECK(std::memcmp(expected.data(), got.data(), got.size) == 0);
        CHECK(pipeline.GetStats().active == 0);
    }
    CHECK(io::close(fd) == 0);
    std::cout << "PASS same-file independent writes, sparse pages, async zero runs\n";
}

void FragmentedReads(const std::string& root) {
    const int a = io::open((root + "/fragmented").c_str(), O_CREAT | O_RDWR | O_EXCL);
    const int b = io::open((root + "/interleaved").c_str(), O_CREAT | O_RDWR | O_EXCL);
    CHECK(a >= 0 && b >= 0);
    Buffer data(MiB), got(4 * MiB), other(4 * MiB);
    std::vector<char> expected(4 * MiB);
    for (unsigned i = 0; i < 4; ++i) {
        std::memset(data.data(), 'a' + i, data.size);
        std::memcpy(expected.data() + i * MiB, data.data(), MiB);
        CHECK(io::pwrite(a, data.data(), MiB, i * MiB) == MiB);
        CHECK(io::pwrite(b, data.data(), MiB, i * MiB) == MiB);
    }
    io::ReadExtent extent; CHECK(io::MapRead(a, 0, 4 * MiB, extent));
    CHECK(extent.bytes == MiB && !extent.zero);
    axiom::UringRead::Request requests[]{{a, got.data(), got.size, 0, -1},
                                       {b, other.data(), other.size, 0, -1}};
    axiom::UringRead::PreadBatch(requests, 2);
    CHECK(requests[0].result == ssize_t(got.size) && requests[1].result == ssize_t(other.size));
    CHECK(std::memcmp(got.data(), expected.data(), got.size) == 0);
    CHECK(std::memcmp(other.data(), expected.data(), got.size) == 0);
    {
        axiom::CompactionReadPipeline pipeline(2); CHECK(pipeline.available());
        const auto x = pipeline.Submit(a, got.data(), got.size, 0);
        const auto y = pipeline.Submit(b, other.data(), other.size, 0);
        CHECK(x && y && pipeline.Wait(x) == ssize_t(got.size) && pipeline.Wait(y) == ssize_t(other.size));
        CHECK(std::memcmp(got.data(), expected.data(), got.size) == 0);
        CHECK(std::memcmp(other.data(), expected.data(), got.size) == 0);
    }
    CHECK(io::close(a) == 0 && io::close(b) == 0);
    std::cout << "PASS fragmented concurrent scan/compaction read continuations\n";
}

void SyncDirectory(const std::string& root) {
    const int fd = io::open(root.c_str(), O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0); CHECK(io::fsync(fd) == 0); CHECK(io::close(fd) == 0);
}

void PeakAllocationAccounting(const io::Options& options, const std::string& root) {
    const auto table = root + "/peak-table", scratch = root + "/peak-scratch";
    const auto wal = root + "/peak-wal", output = root + "/peak-output";
    const auto survivor = root + "/peak-survivor";
    {
        io::Mount mount(root, options);
        const auto empty = mount.stats();
        CHECK(empty.allocated_bytes == 0 && empty.peak_allocated_bytes == 0);
        CHECK(empty.reserved_bytes == empty.capacity_bytes - empty.usable_bytes);
        CHECK(empty.peak_occupied_bytes == empty.reserved_bytes);
        auto reserve = [&](const std::string& path, uint64_t size) {
            const int fd = io::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR);
            CHECK(fd >= 0); CHECK(io::ftruncate(fd, size) == 0); return fd;
        };
        // Extent reservations count even before data is written, with MiB
        // rounding. Names/categories do not affect allocator accounting.
        const int t = reserve(table, 2 * MiB + 1);
        const int s = reserve(scratch, 5 * MiB + 1);
        const int w = reserve(wal, 1);
        CHECK(mount.stats().allocated_bytes == 10 * MiB);
        CHECK(io::unlink(table.c_str()) == 0); mount.sync();
        CHECK(mount.stats().retired_pinned_bytes == 3 * MiB);
        CHECK(mount.stats().allocated_bytes == 10 * MiB);
        CHECK(io::close(t) == 0);
        CHECK(mount.stats().allocated_bytes == 7 * MiB);
        CHECK(io::ftruncate(s, MiB) == 0); mount.sync();
        CHECK(mount.stats().retired_pinned_bytes == 5 * MiB);
        // Reach 11 MiB and free it WITHOUT taking any statistics sample at
        // the maximum. The truncated scratch's reader pins must still count.
        const int o = reserve(output, 4 * MiB);
        CHECK(io::close(s) == 0 && io::close(w) == 0 && io::close(o) == 0);
        for (const auto& path : {scratch, wal, output}) CHECK(io::unlink(path.c_str()) == 0);
        mount.sync();
        const auto drained = mount.stats();
        CHECK(drained.allocated_bytes == 0 && drained.retired_pinned_bytes == 0);
        CHECK(drained.peak_allocated_bytes == 11 * MiB);
        CHECK(drained.peak_occupied_bytes == 11 * MiB + empty.reserved_bytes);

        // Concurrent producers allocate 16 MiB altogether before any unlink.
        std::atomic<bool> okay{true};
        std::vector<std::thread> workers;
        for (unsigned i = 0; i < 8; ++i) workers.emplace_back([&, i] {
            try { CHECK(io::close(reserve(root + "/peak-thread-" + std::to_string(i), 2 * MiB)) == 0); }
            catch (...) { okay = false; }
        });
        for (auto& thread : workers) thread.join();
        CHECK(okay.load());
        for (unsigned i = 0; i < 8; ++i)
            CHECK(io::unlink((root + "/peak-thread-" + std::to_string(i)).c_str()) == 0);
        mount.sync();
        CHECK(mount.stats().allocated_bytes == 0);
        CHECK(mount.stats().peak_allocated_bytes == 16 * MiB);
        CHECK(io::close(reserve(survivor, 2 * MiB)) == 0); mount.sync();
        CHECK(mount.stats().peak_allocated_bytes == 16 * MiB);
    }
    {
        io::Mount reopened(root, options);
        const auto recovered = reopened.stats();
        CHECK(recovered.allocated_bytes == 2 * MiB);
        CHECK(recovered.peak_allocated_bytes == recovered.allocated_bytes);
        CHECK(recovered.peak_occupied_bytes == recovered.allocated_bytes + recovered.reserved_bytes);
        CHECK(io::unlink(survivor.c_str()) == 0); reopened.sync();
        CHECK(reopened.stats().allocated_bytes == 0);
        CHECK(reopened.stats().peak_allocated_bytes == 2 * MiB);
    }
    std::cout << "PASS exact allocation-event peak: transient overlap, rounding, retired pins, concurrent producers and mount-lifetime scope\n";
}

void ExhaustAndRecycle(const io::Options& options, const std::string& root) {
    io::Mount mount(root, options);
    const auto a = root + "/space-victim", b = root + "/space-replacement";
    const auto stats = mount.stats();
    const uint64_t available = stats.usable_bytes - stats.allocated_bytes;
    CHECK(available >= 2 * MiB);
    int fd = io::open(a.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(fd >= 0);
    CHECK(io::ftruncate(fd, available - MiB) == 0);
    Buffer data(2 * MiB); std::memset(data.data(), 0x79, data.size);
    // Exactly one extent fits. Returning its byte count, not -1 or the whole
    // request, lets the caller retry without losing/duplicating completed data.
    CHECK(io::pwrite(fd, data.data(), data.size, available - MiB) == MiB);
    CHECK(io::pwrite(fd, data.data(), 4096, available) == -1 && errno == ENOSPC);
    struct stat size{}; CHECK(io::fstat(fd, &size) == 0); CHECK(uint64_t(size.st_size) == available);
    CHECK(io::unlink(a.c_str()) == 0); SyncDirectory(root);
    int replacement = io::open(b.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(replacement >= 0);
    CHECK(io::ftruncate(replacement, MiB) == -1 && errno == ENOSPC);
    CHECK(io::pread(fd, data.data(), 4096, available - MiB) == 4096);
    CHECK(std::all_of(data.data(), data.data() + 4096, [](char c) { return c == 0x79; }));
    CHECK(io::close(fd) == 0);
    CHECK(io::ftruncate(replacement, available) == 0);
    CHECK(io::pread(replacement, data.data(), data.size, available - data.size) == ssize_t(data.size));
    CHECK(std::all_of(data.data(), data.data() + data.size, [](char c) { return c == 0; }));
    CHECK(io::close(replacement) == 0);
    // No intervening sync: allocation must drain the pending retirement itself.
    CHECK(io::unlink(b.c_str()) == 0);
    fd = io::open(a.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(fd >= 0);
    CHECK(io::ftruncate(fd, available) == 0);
    CHECK(io::close(fd) == 0); CHECK(io::unlink(a.c_str()) == 0); SyncDirectory(root);
    CHECK(mount.stats().allocated_bytes == stats.allocated_bytes);
    CHECK(mount.stats().peak_allocated_bytes == stats.usable_bytes);
    CHECK(mount.stats().peak_occupied_bytes == stats.capacity_bytes);
    std::cout << "PASS ENOSPC partial writes, pinned retirement, automatic drain and zeroed reuse\n";
}

void CrashCatalog(const io::Options& options, const std::string& root) {
    const std::string path = root + "/crash-publication", tmp = root + "/crash-stage";
    for (const char* point : {"after-data-sync", "after-catalog-body", "torn-catalog-header",
                             "after-catalog-header", "after-catalog-sync"}) {
        {
            io::Mount mount(root, options);
            int fd = io::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY); CHECK(fd >= 0);
            CHECK(io::write(fd, "OLD", 3) == 3); CHECK(io::close(fd) == 0); SyncDirectory(root);
        }
        const pid_t child = ::fork(); CHECK(child >= 0);
        if (child == 0) {
            try {
                io::Mount mount(root, options);
                int fd = io::open(tmp.c_str(), O_CREAT | O_TRUNC | O_WRONLY);
                if (fd < 0 || io::write(fd, "NEW", 3) != 3 || io::fsync(fd) != 0 ||
                    io::close(fd) != 0 || io::rename(tmp.c_str(), path.c_str()) != 0) ::_exit(2);
                ::setenv("AXIOM_TEST_STORAGE_CRASH", point, 1);
                SyncDirectory(root); ::_exit(3);
            } catch (const std::exception& e) { std::cerr << "catalog crash child " << point << ": " << e.what() << '\n'; ::_exit(4); }
        }
        int status = 0; CHECK(::waitpid(child, &status, 0) == child);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 86);
        {
            io::Mount mount(root, options);
            int fd = io::open(path.c_str(), O_RDONLY); CHECK(fd >= 0);
            char got[3]; CHECK(io::read(fd, got, 3) == 3); CHECK(io::close(fd) == 0);
            const bool committed = std::strcmp(point, "after-catalog-sync") == 0;
            const bool unpublished = std::strcmp(point, "after-data-sync") == 0 ||
                std::strcmp(point, "after-catalog-body") == 0 || std::strcmp(point, "torn-catalog-header") == 0;
            CHECK(std::memcmp(got, "OLD", 3) == 0 || std::memcmp(got, "NEW", 3) == 0);
            if (committed) CHECK(std::memcmp(got, "NEW", 3) == 0);
            if (unpublished) CHECK(std::memcmp(got, "OLD", 3) == 0);
        }
    }
    std::cout << "PASS catalog crash boundaries and torn-header recovery\n";
}
void PrefixDirectoryEnumeration(const std::string& root) {
    const std::string directory = root + "/prefix-probe";
    CHECK(io::fs::create_directories(directory + "/child"));
    CHECK(io::fs::create_directories(directory + "/bucket-1.rfrag-dir"));
    const std::vector<std::string> files{
        "bucket-1.rfrag-0", "bucket-1.rfrag-1.tmp", "bucket-10.rfrag-0",
        "bucket-1.sst", "child/bucket-1.rfrag-2",
        "bucket-1.rfrag-dir/nested"};
    for (const auto& name : files) {
        const int fd = io::open((directory + '/' + name).c_str(),
                                O_CREAT | O_EXCL | O_WRONLY);
        CHECK(fd >= 0); CHECK(io::close(fd) == 0);
    }
    auto names = [&](const std::string& parent, const std::string& prefix) {
        std::error_code ec;
        const io::fs::directory_iterator snapshot(parent, prefix, ec);
        CHECK(!ec);
        std::vector<std::string> result;
        for (const auto& entry : snapshot)
            result.push_back(entry.path().filename().string());
        std::sort(result.begin(), result.end());
        return result;
    };
    CHECK(names(directory, "bucket-1.rfrag-") ==
          std::vector<std::string>({"bucket-1.rfrag-0", "bucket-1.rfrag-1.tmp",
                                    "bucket-1.rfrag-dir"}));
    CHECK(names(directory, "bucket-10.rfrag-") ==
          std::vector<std::string>({"bucket-10.rfrag-0"}));
    CHECK(names(directory + "/child", "bucket-1.rfrag-") ==
          std::vector<std::string>({"bucket-1.rfrag-2"}));
    CHECK(names(directory, "missing-").empty());
    CHECK(names(directory, "").size() == 6);
    std::error_code ec;
    const io::fs::directory_iterator invalid(directory, "child/file", ec);
    CHECK(ec == std::errc::invalid_argument);
    const io::fs::directory_iterator invalid_nul(directory, std::string("bad\0prefix", 10), ec);
    CHECK(ec == std::errc::invalid_argument);
    const io::fs::directory_iterator absent(directory + "/missing", "bucket-", ec);
    CHECK(ec == std::errc::no_such_file_or_directory);
    const io::fs::directory_iterator snapshot(directory, "bucket-1.rfrag-0", ec);
    CHECK(!ec);
    CHECK(io::fs::remove(directory + "/bucket-1.rfrag-0"));
    size_t seen = 0;
    for (const auto& entry : snapshot) {
        CHECK(entry.path().filename() == "bucket-1.rfrag-0"); ++seen;
    }
    CHECK(seen == 1);
    for (const auto& name : files)
        if (name != "bucket-1.rfrag-0") CHECK(io::fs::remove(directory + '/' + name));
    CHECK(io::fs::remove(directory + "/bucket-1.rfrag-dir"));
    CHECK(io::fs::remove(directory + "/child"));
    CHECK(io::fs::remove(directory));
}
void Exercise(const std::string& backing, const std::string& root, io::Backend backend) {
    io::Options options{backend, backing};
    const auto file = root + "/test.sst";
    std::vector<char> expected(3 * MiB + 731);
    for (size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<char>(i * 37 + i / 101);
    {
        io::Mount mount(root, options);
        CHECK(!fs::exists(root)); // no hidden host metadata directory
        CHECK(io::fs::exists(root));
        PrefixDirectoryEnumeration(root);
        WriteTailAppend(mount, root);
        WriteTailInvalidation(mount, root);
        WriteTailBudget(mount, root);
        ParallelSparse(root);
        FragmentedReads(root);
        CHECK(io::fs::create_directories(root + "/nested/child"));
        io::ofstream stream(root + "/nested/child/metadata");
        for (unsigned i = 0; i < 10000; ++i) stream << i << '\n';
        stream.close(); CHECK(stream.good());
        io::ifstream input(root + "/nested/child/metadata");
        for (unsigned i = 0; i < 10000; ++i) { unsigned value = 0; CHECK(bool(input >> value)); CHECK(value == i); }
        input.clear(); input.seekg(0); CHECK(input.tellg() == 0);
        std::string line; CHECK(bool(std::getline(input, line))); CHECK(line == "0");
        CHECK(input.tellg() == 2); input.close();
        int fd = io::open(file.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600); CHECK(fd >= 0);
        CHECK(io::open(file.c_str(), O_RDWR | O_CREAT | O_EXCL) == -1 && errno == EEXIST);
        CHECK(io::write(fd, expected.data(), expected.size()) == ssize_t(expected.size()));
        CHECK(io::fsync(fd) == 0);
        std::vector<char> got(expected.size());
        CHECK(io::pread(fd, got.data(), got.size(), 0) == ssize_t(got.size())); CHECK(got == expected);
        CHECK(io::lseek(fd, 0, SEEK_SET) == 0);
        int duplicate = io::dup(fd); CHECK(duplicate >= 0);
        char first[13]; CHECK(io::read(duplicate, first, sizeof(first)) == sizeof(first));
        CHECK(io::lseek(fd, 0, SEEK_CUR) == sizeof(first)); CHECK(io::close(duplicate) == 0);
        io::ReadExtent extent;
        CHECK(io::MapRead(fd, 4096, 4096, extent)); CHECK(extent.fd != fd); CHECK(extent.bytes == 4096);
        void* direct = nullptr; CHECK(posix_memalign(&direct, 4096, 4096) == 0);
        CHECK(::pread(extent.fd, direct, extent.bytes, extent.offset) == 4096);
        CHECK(std::memcmp(direct, expected.data() + 4096, 4096) == 0); std::free(direct);
        auto before = mount.stats();
        CHECK(io::unlink(file.c_str()) == 0); CHECK(!io::fs::exists(file));
        SyncDirectory(root);
        auto pinned = mount.stats(); CHECK(pinned.allocated_bytes == before.allocated_bytes);
        CHECK(pinned.retired_pinned_bytes >= 4 * MiB);
        CHECK(io::pread(fd, got.data(), got.size(), 0) == ssize_t(got.size())); CHECK(got == expected);
        CHECK(io::close(fd) == 0);
        CHECK(mount.stats().allocated_bytes + 4 * MiB == before.allocated_bytes);

        fd = io::open(file.c_str(), O_CREAT | O_RDWR | O_EXCL); CHECK(fd >= 0);
        CHECK(io::pwrite(fd, expected.data(), expected.size(), 0) == ssize_t(expected.size()));
        CHECK(io::ftruncate(fd, 123) == 0); CHECK(io::ftruncate(fd, 2 * MiB + 11) == 0);
        std::vector<char> zeroed(2 * MiB + 11);
        CHECK(io::pread(fd, zeroed.data(), zeroed.size(), 0) == ssize_t(zeroed.size()));
        CHECK(std::equal(zeroed.begin(), zeroed.begin() + 123, expected.begin()));
        CHECK(std::all_of(zeroed.begin() + 123, zeroed.end(), [](char c) { return c == 0; }));
        CHECK(io::pwrite(fd, expected.data(), 731, 3 * MiB) == 731);
        CHECK(io::fsync(fd) == 0); CHECK(io::close(fd) == 0);

        // Replacement retains the old inode for readers, independently of name.
        int old = io::open(file.c_str(), O_RDONLY); CHECK(old >= 0);
        int newer = io::open((root + "/new.tmp").c_str(), O_WRONLY | O_CREAT | O_EXCL); CHECK(newer >= 0);
        CHECK(io::write(newer, "replacement", 11) == 11); CHECK(io::fsync(newer) == 0); CHECK(io::close(newer) == 0);
        CHECK(io::rename((root + "/new.tmp").c_str(), file.c_str()) == 0); SyncDirectory(root);
        char bytes[11]; CHECK(io::pread(old, bytes, 11, 0) == 11); CHECK(std::memcmp(bytes, expected.data(), 11) == 0);
        CHECK(io::close(old) == 0);

        // Independent concurrent files and repeated catalog barriers. Deliberate
        // allocator interleaving tests fragmented physical mappings.
        std::atomic<bool> okay{true};
        std::vector<std::thread> workers;
        for (int t = 0; t < 8; ++t) workers.emplace_back([&, t] {
            try {
                const auto name = root + "/thread-" + std::to_string(t);
                const int f = io::open(name.c_str(), O_CREAT | O_EXCL | O_RDWR); CHECK(f >= 0);
                std::vector<char> data(2 * MiB, static_cast<char>('a' + t));
                CHECK(io::write(f, data.data(), data.size()) == ssize_t(data.size()));
                CHECK(io::fsync(f) == 0);
                std::vector<char> copy(data.size()); CHECK(io::pread(f, copy.data(), copy.size(), 0) == ssize_t(copy.size())); CHECK(copy == data);
                CHECK(io::close(f) == 0);
            } catch (...) { okay = false; }
        });
        for (auto& t : workers) t.join();
        CHECK(okay.load());
        SyncDirectory(root);
        // Force multiple catalog bank rotations before recovery.
        const int rotating = io::open((root + "/catalog-rotation").c_str(), O_RDWR | O_CREAT | O_EXCL);
        CHECK(rotating >= 0);
        for (unsigned i = 0; i < 1100; ++i) {
            CHECK(io::pwrite(rotating, &i, sizeof(i), i * sizeof(i)) == sizeof(i));
            CHECK(io::fsync(rotating) == 0);
        }
        CHECK(io::close(rotating) == 0);
        CHECK(mount.stats().catalog_checkpoints >= 3);
    }
    {
        io::Mount reopened(root, options);
        CHECK(!fs::exists(root));
        io::ifstream input(file); std::string text; input >> text; CHECK(text == "replacement"); input.close();
        CHECK(io::fs::file_size(file) == 11);
        for (int t = 0; t < 8; ++t) CHECK(io::fs::file_size(root + "/thread-" + std::to_string(t)) == 2 * MiB);
        size_t entries = 0; for (const auto& e : io::fs::directory_iterator(root)) { CHECK(!e.path().empty()); ++entries; }
        CHECK(entries == 14);
        const int sparse = io::open((root + "/parallel-sparse").c_str(), O_RDONLY);
        CHECK(sparse >= 0);
        std::vector<char> sparse_data(8 * MiB);
        CHECK(io::read(sparse, sparse_data.data(), sparse_data.size()) == ssize_t(sparse_data.size()));
        for (size_t at = 0; at < sparse_data.size(); ++at) {
            const char expected = at < 4096 || (at >= MiB && at < MiB + 4096) ? 'A' :
                ((at >= MiB - 4096 && at < MiB) || (at >= 4 * MiB && at < 4 * MiB + 4096) ? 'B' : 0);
            CHECK(sparse_data[at] == expected);
        }
        CHECK(io::close(sparse) == 0);
        int rotation = io::open((root + "/catalog-rotation").c_str(), O_RDONLY);
        CHECK(rotation >= 0); unsigned last = 0;
        CHECK(io::pread(rotation, &last, sizeof(last), 1099 * sizeof(last)) == sizeof(last)); CHECK(last == 1099);
        CHECK(io::close(rotation) == 0);
        bool busy = false;
        try { io::Mount duplicate(root + "-other", options); }
        catch (const std::system_error& e) {
            busy = e.code().value() == (backend == io::Backend::RawDevice ? EBUSY : EWOULDBLOCK);
        }
        CHECK(busy);
    }
    // A committed overwrite survives _exit without any C++ destructor or mount
    // close. Recovery must not depend on a clean process shutdown.
    const pid_t child = ::fork(); CHECK(child >= 0);
    if (child == 0) {
        try {
            io::Mount mount(root, options);
            int fd = io::open(file.c_str(), O_RDWR);
            if (fd < 0 || io::pwrite(fd, "CRASH", 5, 0) != 5 || io::fsync(fd) != 0) ::_exit(2);
            ::_exit(0);
        } catch (...) { ::_exit(3); }
    }
    int status = 0; CHECK(::waitpid(child, &status, 0) == child); CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    {
        io::Mount mount(root, options); int fd = io::open(file.c_str(), O_RDONLY); CHECK(fd >= 0);
        char text[5]; CHECK(io::read(fd, text, 5) == 5); CHECK(std::memcmp(text, "CRASH", 5) == 0); CHECK(io::close(fd) == 0);
    }
}
int main(int argc, char** argv) {
    try {
        CHECK(::setenv("AXIOM_URING_READ", "1", 1) == 0);
        char pattern[] = "/tmp/axiom-pool-test.XXXXXX";
        const char* made = ::mkdtemp(pattern); CHECK(made);
        const std::string temp = made;
        PrefixDirectoryEnumeration(temp);
        {
            const auto vanished = temp + "/renamed-temporary";
            { std::ofstream file(vanished); file << "metadata"; }
            const io::fs::directory_iterator snapshot(temp);
            CHECK(fs::remove(vanished));
            bool found = false;
            for (const auto& entry : snapshot) if (entry.path() == vanished) {
                CHECK(entry.is_regular_file()); found = true;
            }
            CHECK(found);
        }
        std::string backing = temp + "/pool";
        auto backend = io::Backend::PrewrittenFile;
        if (argc == 3 && std::string(argv[1]) == "--formatted-raw") {
            backing = argv[2]; backend = io::Backend::RawDevice;
            RequireRawUnitFixture(backing);
        } else { CHECK(argc == 1); io::CreatePrewrittenFile(backing, 128 * MiB); }
        PeakAllocationAccounting({backend, backing}, temp + "/logical");
        Exercise(backing, temp + "/logical", backend);
        ExhaustAndRecycle({backend, backing}, temp + "/logical");
        CrashCatalog({backend, backing}, temp + "/logical");
        if (backend == io::Backend::RawDevice) {
            // Reformat the explicitly supplied disposable fixture while its
            // old catalog has many frames. A short new log must never replay
            // those stale records, even after several mount/epoch rotations.
            // Preserve the explicit fixture prefix even when its physical
            // device is larger; never expand a 128 MiB test to the full drive.
            io::FormatExisting({backend, backing}, fs::canonical(backing).string(), 128 * MiB);
            for (unsigned cycle = 0; cycle < 4; ++cycle) {
                io::Mount mount(temp + "/logical", {backend, backing});
                CHECK(mount.stats().capacity_bytes == 128 * MiB);
                CHECK(mount.stats().files == 0 && mount.stats().allocated_bytes == 0);
            }
            std::cout << "PASS raw reformat rejects every old catalog tail\n";
        }
        if (backend == io::Backend::PrewrittenFile) {
            RejectFileCapacity(backing);
            bool refused = false; try { io::CreatePrewrittenFile(backing, 128 * MiB); } catch (const std::system_error& e) { refused = e.code().value() == EEXIST; }
            CHECK(refused);
            CHECK(fs::file_size(backing) == 128 * MiB);
            fs::remove(backing);
        }
        fs::remove(temp);
        std::cout << "PASS storage pool: direct I/O, namespace, pinning, concurrent files, reopen, unclean exit\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
