#include "database.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>

#include <fcntl.h>
#include <unistd.h>

namespace axiom {

struct FdCacheEpochTestPeer {
    static bool Run(const std::filesystem::path& dir) {
        Database::FdCache cache;
        const std::filesystem::path path = dir / "bucket-32-0010.sst";
        const std::filesystem::path replacement = dir / "replacement.sst";

        auto write_page = [](const std::filesystem::path& file, uint8_t byte) {
            const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) return false;
            void* page = nullptr;
            if (::posix_memalign(&page, 4096, 4096) != 0) {
                ::close(fd);
                return false;
            }
            std::memset(page, byte, 4096);
            const bool ok = ::write(fd, page, 4096) == 4096 && ::fsync(fd) == 0;
            std::free(page);
            return ::close(fd) == 0 && ok;
        };
        auto read_byte = [](int fd, uint8_t* byte) {
            void* page = nullptr;
            if (::posix_memalign(&page, 4096, 4096) != 0) return false;
            const ssize_t n = ::pread(fd, page, 4096, 0);
            if (n == 4096) *byte = static_cast<uint8_t*>(page)[0];
            std::free(page);
            return n == 4096;
        };

        if (!write_page(path, 0x11)) return false;
        const Database::FdCache::Key old_key{1, 10};
        Database::FdCache::Ent* old_ent =
            cache.Acquire(old_key, 32, path.c_str());
        if (old_ent == nullptr) return false;

        if (!write_page(replacement, 0x22)) return false;
        std::error_code ec;
        std::filesystem::rename(replacement, path, ec);
        if (ec) return false;

        // The old immutable metadata image must keep seeing its old inode.
        Database::FdCache::Ent* old_again =
            cache.Acquire(old_key, 32, path.c_str());
        if (old_again != old_ent) return false;

        // A new publication at the identical logical path must open the new
        // inode, never reuse the old entry.
        const Database::FdCache::Key new_key{2, 10};
        Database::FdCache::Ent* new_ent =
            cache.Acquire(new_key, 32, path.c_str());
        if (new_ent == nullptr || new_ent == old_ent) return false;

        uint8_t old_byte = 0;
        uint8_t new_byte = 0;
        const bool contents_ok = read_byte(old_ent->fd, &old_byte) &&
                                 read_byte(new_ent->fd, &new_byte) &&
                                 old_byte == 0x11 && new_byte == 0x22;
        cache.Release(old_key, old_again);
        cache.Release(old_key, old_ent);
        cache.Release(new_key, new_ent);
        cache.DropBucket(32);
        return contents_ok;
    }
};

}  // namespace axiom

int main() {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("axiom-fd-cache-incarnation-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (!std::filesystem::create_directories(dir, ec) || ec) {
        std::cerr << "cannot create test directory: " << ec.message() << '\n';
        return 1;
    }
    const bool ok = axiom::FdCacheEpochTestPeer::Run(dir);
    std::filesystem::remove_all(dir, ec);
    if (!ok) {
        std::cerr << "FD cache aliased two bucket incarnations\n";
        return 1;
    }
    std::cout << "FD cache incarnations isolate recycled SST paths\n";
    return 0;
}
