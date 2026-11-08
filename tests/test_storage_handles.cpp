#include "storage_io.h"

#include <atomic>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <unistd.h>

namespace io = axiom::storage;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::string(#x) + " errno=" + std::to_string(errno)); } while (0)

int main(int argc, char** argv) {
    try {
        std::string root;
        if (argc == 2) {
            root = std::filesystem::absolute(argv[1]);
            CHECK(std::filesystem::create_directory(root));
        } else {
            CHECK(argc == 1);
            char pattern[] = "/tmp/axiom-storage-handles-XXXXXX";
            const char* created = ::mkdtemp(pattern);
            CHECK(created); root = created;
        }
        const auto backing = root + "/fixture.pool";
        io::CreatePrewrittenFile(backing, 64ull << 20);
        {
            io::Mount mount(root + "/logical", {io::Backend::PrewrittenFile, backing});
            const auto path = root + "/logical/pinned";
            const int original = io::open(path.c_str(), O_CREAT | O_RDWR | O_EXCL);
            CHECK(original >= 0);
            CHECK(io::write(original, "saved", 5) == 5);
            CHECK(io::fsync(original) == 0);
            std::vector<int> held{original};
            // This exact old boundary failed a 15B mixed workload. Exercise
            // both independent open descriptions and aliases of one owner.
            for (size_t i = 1; i <= 65536; ++i) {
                const int fd = i % 4 ? io::dup(original) : io::open(path.c_str(), O_RDONLY);
                CHECK(fd >= 0); held.push_back(fd);
            }
            const int overflow = held.back();
            std::atomic<bool> stop{false}, okay{true};
            std::atomic<uint64_t> reads{0};
            std::thread reader([&] {
                while (!stop.load(std::memory_order_acquire)) {
                    for (int fd : {original, overflow}) {
                        struct stat st{};
                        io::ReadExtent mapped;
                        if (io::fstat(fd, &st) != 0 || st.st_size != 5 ||
                            !io::MapRead(fd, 0, 5, mapped) || mapped.bytes != 5 || mapped.zero)
                            okay = false;
                    }
                    ++reads;
                }
            });
            while (!reads.load()) std::this_thread::yield();
            std::vector<int> a, b;
            auto grow = [&](std::vector<int>& descriptors) {
                for (size_t i = 0; i < 32768; ++i) {
                    const int fd = io::dup(original);
                    if (fd < 0) { okay = false; break; }
                    descriptors.push_back(fd);
                }
            };
            std::thread first(grow, std::ref(a)), second(grow, std::ref(b));
            first.join(); second.join();
            stop.store(true, std::memory_order_release); reader.join();
            CHECK(okay && reads > 0);
            held.insert(held.end(), a.begin(), a.end());
            held.insert(held.end(), b.begin(), b.end());
            CHECK(held.size() == 131073);
            // An ordinary new open/sync must remain possible above the old
            // ceiling, including while every prior descriptor remains pinned.
            const int writable = io::open(path.c_str(), O_RDWR);
            CHECK(writable >= 0 && io::fsync(writable) == 0);
            CHECK(io::close(writable) == 0);
            struct stat st{};
            CHECK(io::fstat(writable, &st) == -1 && errno == EBADF);
            CHECK(io::fstat(INT_MAX, &st) == -1 && errno == EBADF);
            CHECK(io::close(INT_MAX) == -1 && errno == EBADF);
            // Duplicate offsets and unlinked inode ownership are unchanged.
            const int alias = io::dup(original); CHECK(alias >= 0);
            CHECK(io::lseek(alias, 2, SEEK_SET) == 2);
            char bytes[3]; CHECK(io::read(original, bytes, 3) == 3);
            CHECK(std::memcmp(bytes, "ved", 3) == 0);
            CHECK(io::close(alias) == 0);
            const auto allocated = mount.stats().allocated_bytes;
            CHECK(io::unlink(path.c_str()) == 0); mount.sync();
            CHECK(mount.stats().allocated_bytes == allocated);
            CHECK(mount.stats().retired_pinned_bytes > 0);
            for (size_t i = 1; i < held.size(); ++i) CHECK(io::close(held[i]) == 0);
            char data[5]; CHECK(io::pread(original, data, 5, 0) == 5);
            CHECK(std::memcmp(data, "saved", 5) == 0);
            CHECK(io::close(original) == 0);
            CHECK(mount.stats().allocated_bytes == 0);
            CHECK(mount.stats().write_tail_bytes == 0);
            // Closed slots are usable again, with ordinary EBADF on a second
            // close before any new allocation can reuse that descriptor.
            for (size_t i = 0; i < 65537; ++i) {
                const int fd = io::open((root + "/logical").c_str(), O_RDONLY | O_DIRECTORY);
                CHECK(fd >= 0 && io::close(fd) == 0);
                CHECK(io::close(fd) == -1 && errno == EBADF);
            }
        }
        std::filesystem::remove_all(root);
        std::cout << "PASS 131073 live pool handles, concurrent growth/read, open/sync, dup offsets, unlink pins, slot reuse and invalid descriptors\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL storage handles: " << error.what() << '\n';
        return 1;
    }
}
