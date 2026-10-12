#include "file_number_allocator.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace {
bool fail_file_sync = false, fail_directory_sync = false;
}
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    struct stat info{};
    if (::fstat(fd, &info) != 0) return -1;
    if (S_ISDIR(info.st_mode) ? fail_directory_sync : fail_file_sync) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

namespace {
namespace io = axiom::storage;
namespace fs = axiom::storage::fs;
using Path = std::filesystem::path;
using Allocator = axiom::FileNumberAllocator;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
uint64_t Next(Allocator& allocator) {
    std::error_code error = std::make_error_code(std::errc::io_error);
    const auto number = allocator.Allocate(error);
    if (error) throw std::system_error(error);
    Require(number != 0, "zero file number issued");
    return number;
}
bool RejectOpen(const Path& path, uint64_t minimum = 1) {
    try { Allocator allocator(path.string(), minimum); }
    catch (const std::system_error&) { return true; }
    return false;
}
void Store(const Path& directory, uint64_t reserved, bool damage = false) {
    std::array<uint8_t, 24> bytes{'A', 'X', 'F', 'N', 'U', 'M', '0', '1'};
    for (size_t i = 0; i < 8; ++i) bytes[8 + i] = static_cast<uint8_t>(reserved >> (8 * i));
    const auto hash = XXH3_64bits(bytes.data(), 16);
    for (size_t i = 0; i < 8; ++i) bytes[16 + i] = static_cast<uint8_t>(hash >> (8 * i));
    if (damage) bytes[8] ^= 1;
    const auto path = directory / Allocator::kStateFile;
    const int fd = io::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    Require(fd >= 0, "cannot open counter fixture");
    const bool written = io::write(fd, bytes.data(), bytes.size()) == ssize_t(bytes.size());
    const bool closed = io::close(fd) == 0;
    Require(written && closed, "cannot write counter fixture");
}

uint64_t ConcurrentAndReopen(const Path& directory) {
    fs::create_directories(directory);
    std::vector<uint64_t> issued;
    {
        Allocator allocator(directory.string());
        std::vector<std::future<std::vector<uint64_t>>> jobs;
        for (unsigned thread = 0; thread < 4; ++thread)
            jobs.push_back(std::async(std::launch::async, [&] {
                std::vector<uint64_t> numbers;
                for (unsigned i = 0; i < 600; ++i) numbers.push_back(Next(allocator));
                return numbers;
            }));
        for (auto& job : jobs) {
            auto numbers = job.get();
            issued.insert(issued.end(), numbers.begin(), numbers.end());
        }
    }
    std::sort(issued.begin(), issued.end());
    Require(issued.size() == 2400, "lost an allocation result");
    for (size_t i = 0; i < issued.size(); ++i)
        Require(issued[i] == i + 1, "concurrent allocation repeated/skipped a number");
    Allocator reopened(directory.string(), issued.back() + 1);
    const auto number = Next(reopened);
    Require(number > issued.back(), "reopen reused an issued number");
    Require(number == 3 * Allocator::kReservationSize + 1,
            "reopen reused the prior reservation's unused tail");
    return number;
}

void CorruptionAndExhaustion(const Path& root) {
    const auto directory = root / "counter-errors";
    fs::create_directories(directory);
    Require(RejectOpen(directory, 2), "missing state accepted modern files");
    Require(RejectOpen(directory, 0), "zero recovered minimum accepted");
    Store(directory, 1025, true);
    Require(RejectOpen(directory), "counter checksum damage accepted");
    Store(directory, 0);
    Require(RejectOpen(directory), "zero high-water mark accepted");
    Store(directory, 1025);
    Require(RejectOpen(directory, 1026), "counter behind recovered files accepted");
    const auto path = directory / Allocator::kStateFile;
    const int fd = io::open(path.c_str(), O_WRONLY);
    Require(fd >= 0 && io::ftruncate(fd, 23) == 0 && io::close(fd) == 0,
            "cannot truncate counter fixture");
    Require(RejectOpen(directory), "truncated counter accepted");
    Store(directory, UINT64_MAX - 1);
    {
        Allocator allocator(directory.string());
        Require(Next(allocator) == UINT64_MAX - 1, "last valid identity lost");
        std::error_code error;
        Require(allocator.Allocate(error) == 0 && error == std::errc::value_too_large,
                "file-number exhaustion wrapped");
    }
    Allocator exhausted(directory.string());
    std::error_code error;
    Require(exhausted.Allocate(error) == 0 && error == std::errc::value_too_large,
            "exhausted counter restarted after reopen");
}

void SyncFailures(const Path& root) {
    for (bool directory_sync : {false, true}) {
        for (bool prior_reservation : {false, true}) {
            const auto directory = root / (std::string(directory_sync ? "dir" : "file") +
                (prior_reservation ? "-after-reservation" : "-initial"));
            fs::create_directories(directory);
            uint64_t last = 0;
            {
                Allocator allocator(directory.string());
                if (prior_reservation)
                    for (uint64_t i = 0; i < Allocator::kReservationSize; ++i)
                        last = Next(allocator);
                fail_directory_sync = directory_sync;
                fail_file_sync = !directory_sync;
                std::error_code error;
                const auto number = allocator.Allocate(error);
                fail_directory_sync = fail_file_sync = false;
                Require(number == 0 && error == std::errc::io_error,
                        "failed durable reservation issued an identity");
                error.clear();
                Require(allocator.Allocate(error) == 0 && error == std::errc::io_error,
                        "uncertain reservation was reused without reopening");
            }
            Allocator reopened(directory.string(), last + 1);
            const auto expected = last + 1 + (directory_sync ? Allocator::kReservationSize : 0);
            Require(Next(reopened) == expected, "reopen mishandled failed reservation state");
        }
    }
}

void AbruptExit(const Path& root) {
    const auto directory = root / "abrupt-exit";
    fs::create_directories(directory);
    const pid_t child = ::fork();
    Require(child >= 0, "fork failed");
    if (child == 0) {
        try {
            Allocator allocator(directory.string());
            if (Next(allocator) != 1) ::_exit(2);
            ::_exit(0); // No destructor/close-time persistence may be required.
        } catch (...) { ::_exit(3); }
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
            WEXITSTATUS(status) == 0, "abrupt-exit child failed");
    Allocator reopened(directory.string(), 2);
    Require(Next(reopened) == Allocator::kReservationSize + 1,
            "abrupt exit reused a potentially issued identity");
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-file-numbers-" + std::to_string(getpid()));
    try {
        fs::create_directories(root);
        ConcurrentAndReopen(root / "concurrent");
        CorruptionAndExhaustion(root);
        SyncFailures(root);
        AbruptExit(root);
        const auto backing = root / "pool", logical = root / "logical";
        io::CreatePrewrittenFile(backing.string(), 128ull << 20);
        const io::Options options{io::Backend::PrewrittenFile, backing.string()};
        uint64_t last = 0;
        {
            io::Mount mount(logical.string(), options);
            last = ConcurrentAndReopen(logical / "concurrent");
            CorruptionAndExhaustion(logical);
            mount.sync();
        }
        Require(!std::filesystem::exists(logical), "pool metadata escaped to host files");
        {
            io::Mount mount(logical.string(), options);
            Allocator allocator((logical / "concurrent").string(), last + 1);
            Require(Next(allocator) > last, "pool remount reused a file identity");
        }
        std::cout << "PASS file identities: concurrent, crash, corruption, sync failure and pool reopen\n";
    } catch (const std::exception& error) {
        fail_directory_sync = fail_file_sync = false;
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
