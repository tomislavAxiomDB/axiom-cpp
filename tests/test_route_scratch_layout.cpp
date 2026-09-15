#include "route_scratch_layout.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
using axiom::RouteScratchLayout;
constexpr size_t kBlock = 48u << 10;
void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
template<class Fn> void Reject(Fn&& fn) {
    bool rejected = false;
    try { fn(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "invalid layout/address was accepted");
}

void RoundTrip(size_t files) {
    constexpr size_t kBlocks = 257;  // deliberately not divisible by 3 or 8
    RouteScratchLayout layout(files, kBlock, kBlocks);
    std::string dir = (std::filesystem::temp_directory_path() /
                       "axiom-route-layout-XXXXXX").string();
    Check(::mkdtemp(dir.data()) != nullptr, "mkdtemp failed");
    struct Cleanup {
        std::string path;
        std::vector<int> fds;
        ~Cleanup() {
            for (int fd : fds) ::close(fd);
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{dir, {}};
    uint64_t capacity = 0;
    for (size_t file = 0; file < files; ++file) {
        const std::string path = dir + "/bucket-1-bottom-epoch-c0-s" +
                                 std::to_string(file) + ".route";
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL |
                                            O_CLOEXEC | O_DIRECT, 0600);
        Check(fd >= 0, "open direct scratch failed");
        cleanup.fds.push_back(fd);
        Check(::fallocate(fd, 0, 0, layout.Capacity(file)) == 0,
              "fallocate scratch failed");
        capacity += layout.Capacity(file);
    }
    Check(capacity == kBlocks * kBlock, "aggregate reservation amplified");
    struct Record { uint64_t location = 0; size_t bytes = 0; };
    std::array<Record, kBlocks> records{};
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::vector<std::thread> workers;
    for (size_t worker = 0; worker < 24; ++worker) {
        workers.emplace_back([&] {
            try {
                void* raw = nullptr;
                Check(::posix_memalign(&raw, 4096, kBlock) == 0, "aligned buffer");
                std::unique_ptr<void, decltype(&std::free)> owner(raw, &std::free);
                std::memset(raw, 0x5a, kBlock);
                for (;;) {
                    const size_t index = next.fetch_add(1);
                    if (index >= kBlocks) break;
                    // Mix full blocks and every 4 KiB-aligned tail length.
                    const size_t bytes = (index % 12 + 1) * 4096;
                    const uint64_t location = layout.Allocate(bytes);
                    const uint64_t marker = index;
                    std::memcpy(raw, &marker, sizeof(marker));
                    size_t done = 0;
                    while (done < bytes) {
                        const ssize_t n = ::pwrite(cleanup.fds[layout.File(location)],
                            static_cast<char*>(raw) + done, bytes - done,
                            RouteScratchLayout::Offset(location) + done);
                        if (n < 0 && errno == EINTR) continue;
                        Check(n > 0 && static_cast<size_t>(n) <= bytes - done &&
                              n % 4096 == 0, "direct pwrite failed");
                        done += n;
                    }
                    records[index] = {location, bytes};
                }
            } catch (const std::exception& e) {
                std::cerr << e.what() << '\n';
                failed.store(true);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    Check(!failed.load(), "concurrent writer failed");
    Reject([&] { layout.Allocate(4096); });

    void* raw = nullptr;
    Check(::posix_memalign(&raw, 4096, kBlock) == 0, "verify buffer");
    std::unique_ptr<void, decltype(&std::free)> owner(raw, &std::free);
    uint64_t bytes = 0;
    for (size_t index = 0; index < kBlocks; ++index) {
        const auto& record = records[index];
        Check(record.bytes != 0, "missing completed extent");
        size_t done = 0;
        while (done < record.bytes) {
            const ssize_t n = ::pread(cleanup.fds[layout.File(record.location)],
                static_cast<char*>(raw) + done, record.bytes - done,
                RouteScratchLayout::Offset(record.location) + done);
            if (n < 0 && errno == EINTR) continue;
            Check(n > 0 && static_cast<size_t>(n) <= record.bytes - done &&
                  n % 4096 == 0, "direct pread failed");
            done += n;
        }
        uint64_t marker = UINT64_MAX;
        std::memcpy(&marker, raw, sizeof(marker));
        Check(marker == index, "offset collision or wrong file");
        const auto* data = static_cast<const unsigned char*>(raw);
        for (size_t byte = sizeof(marker); byte < record.bytes; ++byte)
            Check(data[byte] == 0x5a, "short/misaddressed payload");
        bytes += record.bytes;
    }
    Check(bytes == layout.WrittenBytes(), "physical-byte ledger mismatch");
    std::cout << "roundtrip files=" << files << " blocks=" << kBlocks
              << " bytes=" << bytes << " capacity=" << capacity << '\n';
}
}  // namespace

int main() {
    try {
        Reject([] { RouteScratchLayout layout(0, kBlock, 1); });
        Reject([] { RouteScratchLayout layout(9, kBlock, 1); });
        Reject([] { RouteScratchLayout layout(1, 4097, 1); });
        Reject([] { RouteScratchLayout layout(1, kBlock, 0); });
        Reject([] { RouteScratchLayout layout(1, 4096, UINT64_MAX); });
        RouteScratchLayout one(1, kBlock, 4);
        Reject([&] { one.Allocate(0); });
        Reject([&] { one.Allocate(4097); });
        Reject([&] { one.Allocate(kBlock + 4096); });
        Check(one.WrittenBytes() == 0, "invalid length changed allocator");
        Check(one.Allocate(4096) == 0 && one.Allocate(kBlock) == 4096,
              "single-file locations changed");
        Reject([&] { one.File(1); });
        Reject([&] { one.File(8); });
        Reject([&] { one.Capacity(1); });
        RouteScratchLayout small(8, 4096, 3);
        uint64_t capacity = 0;
        for (size_t file = 0; file < 8; ++file) capacity += small.Capacity(file);
        Check(capacity == 3 * 4096, "sub-stripe reservation amplified");
        for (size_t file = 0; file < 3; ++file)
            Check(small.Allocate(4096) == file, "small stripe assignment");
        for (size_t files : {size_t{1}, size_t{3}, size_t{8}}) RoundTrip(files);
        std::cout << "route scratch layout tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << "route scratch layout test failed: " << e.what() << '\n';
        return 1;
    }
}
