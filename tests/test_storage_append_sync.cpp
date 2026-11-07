#include "storage_io.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace io = axiom::storage;
#define CHECK(x) do { if (!(x)) throw std::runtime_error("check failed: " #x); } while (0)
namespace {
constexpr size_t page = 4096;
std::atomic<int> watched{-1};
std::atomic<off_t> held_offset{-1}, data_start{0};
std::atomic<bool> held{false}, release_data{false}, data_done{false};
std::atomic<unsigned> bodies{0}, headers{0}, barriers{0};
std::atomic<bool> premature{false};
struct Buffer {
    void* data = nullptr;
    Buffer() { CHECK(posix_memalign(&data, page, page) == 0); std::memset(data, 'V', page); }
    ~Buffer() { std::free(data); }
};
template<class F> bool Wait(F f) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!f() && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
    return f();
}
struct Completion {
    std::atomic<unsigned> calls{0};
    std::atomic<bool> entered{false};
    bool wait = false;
    int error = 0;
    static int Run(void* p) noexcept {
        auto& c = *static_cast<Completion*>(p);
        ++c.calls; c.entered = true;
        if (c.wait) while (!data_done.load()) std::this_thread::yield();
        errno = ENOTTY; // error-path settlement must preserve the original errno
        return c.error;
    }
};
}
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" int __real_fdatasync(int);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t at) {
    if (fd == watched && at == held_offset) {
        held = true;
        while (!release_data.load()) std::this_thread::yield();
    }
    const auto result = __real_pwrite(fd, data, size, at);
    if (fd == watched && at < data_start && result > 0) {
        uint64_t first = 0; std::memcpy(&first, data, sizeof(first));
        if (first == 0x31474f4c4d5841ull) {
            ++headers; if (!data_done.load()) premature = true;
        } else ++bodies;
    }
    return result;
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fd == watched) { ++barriers; if (!data_done.load()) premature = true; }
    return __real_fdatasync(fd);
}

void Overlap(const io::Options& options, const std::string& root) {
    {
        io::Mount mount(root, options);
        const int fd = io::open((root + "/log").c_str(), O_CREAT | O_EXCL | O_RDWR);
        CHECK(fd >= 0); Buffer bytes;
        CHECK(io::pwrite(fd, bytes.data, page, 0) == ssize_t(page)); CHECK(io::fsync(fd) == 0);
        io::ReadExtent first; CHECK(io::MapRead(fd, 0, page, first));
        watched = first.fd; data_start = first.offset; held_offset = first.offset + page;
        std::atomic<ssize_t> written{-1};
        std::thread data([&] { written = io::pwrite(fd, bytes.data, page, page); data_done = true; });
        const bool blocked = Wait([] { return held.load(); });
        Completion complete; complete.wait = true;
        std::atomic<int> result{-2};
        std::thread sync([&] { result = io::fsync_after_append(fd, 2 * page, Completion::Run, &complete); });
        const bool overlapped = Wait([&] { return complete.entered.load(); });
        const bool safe = bodies == 1 && headers == 0 && barriers == 0 && result == -2 && !premature;
        struct stat info{}; const bool eof_unchanged = io::fstat(fd, &info) == 0 && info.st_size == off_t(page);
        // The shared gate must allow another aligned write while completion is held.
        std::atomic<bool> independent{false};
        std::thread other([&] { independent = io::pwrite(fd, bytes.data, page, 2 * page) == ssize_t(page); });
        const bool progressed = Wait([&] { return independent.load(); });
        io::ReadExtent hole; const bool unexposed = io::MapRead(fd, page, page, hole) && hole.zero;
        release_data = true; data.join(); other.join(); sync.join(); watched = -1;
        CHECK(blocked && overlapped && safe && eof_unchanged && progressed && unexposed);
        CHECK(written == ssize_t(page) && result == 0 && complete.calls == 1 && !premature);
        CHECK(headers == 1 && barriers == 2 && bodies == 1);
        // A lying/incomplete callback cannot publish projected unwritten pages.
        Completion incomplete;
        CHECK(io::fsync_after_append(fd, 4 * page, Completion::Run, &incomplete) == -1 && errno == EIO);
        CHECK(incomplete.calls == 1 && io::fstat(fd, &info) == 0 && info.st_size == off_t(3 * page));
        Completion failed; failed.error = ENOSPC;
        CHECK(io::fsync_after_append(fd, 4 * page, Completion::Run, &failed) == -1 && errno == ENOSPC);
        CHECK(failed.calls == 1);
        Completion invalid;
        CHECK(io::fsync_after_append(fd, 7, Completion::Run, &invalid) == -1 && errno == EINVAL);
        CHECK(invalid.calls == 1);
        CHECK(io::fsync(fd) == 0);
        // Another sync has already persisted this prefix. Preserve the usual
        // empty-catalog fast path: completion and data barrier, no body/header.
        bodies = 0; headers = 0; barriers = 0; held_offset = -1; watched = first.fd;
        Completion covered;
        const int covered_result = io::fsync_after_append(fd, 2 * page, Completion::Run, &covered);
        watched = -1;
        CHECK(covered_result == 0 && covered.calls == 1 && bodies == 0 && headers == 0 && barriers == 1);
        CHECK(io::close(fd) == 0);
    }
    {
        io::Mount mount(root, options); const int fd = io::open((root + "/log").c_str(), O_RDONLY);
        CHECK(fd >= 0); struct stat info{}; CHECK(io::fstat(fd, &info) == 0 && info.st_size == off_t(3 * page));
        Buffer bytes; CHECK(io::pread(fd, bytes.data, page, page) == ssize_t(page));
        for (size_t i = 0; i < page; ++i) CHECK(static_cast<char*>(bytes.data)[i] == 'V');
        CHECK(io::close(fd) == 0);
    }
    std::cout << "PASS body/data overlap, ordered publication, independent writer, completion failures and reopen\n";
}

void Crash(const io::Options& options, const std::string& root) {
    for (const char* point : {"after-catalog-body", "after-data-sync", "torn-catalog-header",
                             "after-catalog-header", "after-catalog-sync"}) {
        const std::string path = root + '/' + point;
        {
            io::Mount mount(root, options); const int fd = io::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR);
            CHECK(fd >= 0); Buffer bytes; CHECK(io::pwrite(fd, bytes.data, page, 0) == ssize_t(page));
            CHECK(io::fsync(fd) == 0 && io::close(fd) == 0);
        }
        const pid_t child = ::fork(); CHECK(child >= 0);
        if (child == 0) {
            io::Mount mount(root, options); const int fd = io::open(path.c_str(), O_RDWR);
            CHECK(fd >= 0);
            struct Write {
                int fd;
                static int Run(void* p) noexcept {
                    const auto& w = *static_cast<Write*>(p);
                    int error = 0;
                    std::thread data([&] {
                        alignas(page) char bytes[page]; std::memset(bytes, 'N', sizeof(bytes));
                        error = io::pwrite(w.fd, bytes, page, page) == ssize_t(page) ? 0 : EIO;
                    });
                    data.join();
                    return error;
                }
            } write{fd};
            // Data begins only when completion is requested. Join its worker
            // before returning so the later crash boundaries leave no finished
            // joinable fixture thread. A separate writer thread is required:
            // fsync_after_append already holds this thread's shared file gate.
            ::setenv("AXIOM_TEST_STORAGE_CRASH", point, 1);
            (void)io::fsync_after_append(fd, 2 * page, Write::Run, &write); ::_exit(3);
        }
        int status = 0; CHECK(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 86);
        io::Mount mount(root, options); const int fd = io::open(path.c_str(), O_RDONLY); CHECK(fd >= 0);
        struct stat info{}; CHECK(io::fstat(fd, &info) == 0);
        const bool published = std::strcmp(point, "after-catalog-header") == 0 || std::strcmp(point, "after-catalog-sync") == 0;
        CHECK(info.st_size == off_t(published ? 2 * page : page));
        if (published) {
            Buffer bytes; CHECK(io::pread(fd, bytes.data, page, page) == ssize_t(page));
            for (size_t i = 0; i < page; ++i) CHECK(static_cast<char*>(bytes.data)[i] == 'N');
        }
        CHECK(io::close(fd) == 0);
    }
    std::cout << "PASS prospective catalog body crash boundaries and acknowledged prefix recovery\n";
}
int main() {
    try {
        const auto temp = std::filesystem::temp_directory_path() / ("axiom-append-sync-" + std::to_string(::getpid()));
        CHECK(std::filesystem::create_directory(temp));
        const io::Options options{io::Backend::PrewrittenFile, (temp / "pool").string()};
        io::CreatePrewrittenFile(options.path, 128ull << 20);
        Overlap(options, (temp / "logical").string()); Crash(options, (temp / "logical").string());
        std::filesystem::remove_all(temp);
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
