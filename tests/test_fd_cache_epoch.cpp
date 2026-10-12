#include "database.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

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
        cache.DropFile(old_key);
        // The same routing number already has a newer physical incarnation.
        // Releasing the old view must leave that descriptor and pin intact.
        auto* new_again = cache.Acquire(new_key, 32, path.c_str());
        const bool isolated = new_again == new_ent && !new_ent->doomed;
        cache.Release(new_key, new_again);
        cache.Release(new_key, new_ent);
        cache.DropIncarnation(new_key.bucket_incarnation);
        return contents_ok && isolated;
    }

    static bool RunLiveRetention(const std::filesystem::path& dir) {
        Database::FdCache cache;
        struct File {
            Database::FdCache::Key key;
            Database::FdCache::Ent* entry;
            int fd;
            std::string path;
        };
        std::vector<File> files;
        // Deliberately put more than the former 512-entry limit in ONE shard.
        // These are distinct real files, not pins retaining already-evicted
        // entries. Every Release must leave its live file cached at refs == 0.
        constexpr size_t count = 600;
        for (uint64_t id = 0; files.size() < count; ++id) {
            const Database::FdCache::Key key{17, id};
            if (Database::FdCache::ShardOf(key) != 0) continue;
            const std::string path =
                (dir / ("live-" + std::to_string(id) + ".sst")).string();
            const int created = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (created < 0 || ::close(created) != 0) return false;
            auto* entry = cache.Acquire(key, 32, path.c_str());
            if (entry == nullptr) return false;
            files.push_back(File{key, entry, entry->fd, path});
            cache.Release(key, entry);
        }
        if (cache.shards[0].map.size() != count) {
            std::cerr << "live descriptors were evicted by a capacity limit\n";
            return false;
        }
        for (const auto& file : files) {
            auto* entry = cache.Acquire(file.key, 32, file.path.c_str());
            if (entry != file.entry || entry->fd != file.fd || entry->refs != 1)
                return false;
            cache.Release(file.key, entry);
        }

        // Retirement must still close unpinned files, retain a pinned reader,
        // and leave another bucket's live descriptor untouched.
        const Database::FdCache::Key other_key{18, 0};
        auto* other = cache.Acquire(other_key, 64, files.back().path.c_str());
        if (other == nullptr) return false;
        const int other_fd = other->fd;
        cache.Release(other_key, other);
        auto* pinned = cache.Acquire(files[0].key, 32, files[0].path.c_str());
        if (pinned != files[0].entry) return false;
        const int pinned_fd = pinned->fd;
        cache.DropBucket(32);
        if (!pinned->doomed || ::fcntl(pinned_fd, F_GETFD) < 0 ||
            ::fcntl(other_fd, F_GETFD) < 0) return false;
        for (size_t i = 1; i < files.size(); ++i) {
            errno = 0;
            if (::fcntl(files[i].fd, F_GETFD) != -1 || errno != EBADF)
                return false;
        }
        size_t remaining = 0;
        for (const auto& shard : cache.shards) remaining += shard.map.size();
        if (remaining != 1) return false;
        cache.Release(files[0].key, pinned);
        errno = 0;
        if (::fcntl(pinned_fd, F_GETFD) != -1 || errno != EBADF) return false;
        auto* other_again = cache.Acquire(other_key, 64, files.back().path.c_str());
        if (other_again != other || other_again->fd != other_fd) return false;
        cache.Release(other_key, other_again);
        cache.DropBucket(32);  // already retired: idempotent
        cache.DropBucket(64);
        errno = 0;
        return ::fcntl(other_fd, F_GETFD) == -1 && errno == EBADF;
    }
};

}  // namespace axiom

int main() {
    std::string dir_template =
        (std::filesystem::temp_directory_path() / "axiom-fd-cache-XXXXXX").string();
    char* created = ::mkdtemp(dir_template.data());
    if (created == nullptr) {
        std::cerr << "cannot create test directory: " << std::strerror(errno) << '\n';
        return 1;
    }
    const std::filesystem::path dir(created);
    std::error_code ec;
    const bool ok = axiom::FdCacheEpochTestPeer::Run(dir) &&
                    axiom::FdCacheEpochTestPeer::RunLiveRetention(dir);
    std::filesystem::remove_all(dir, ec);
    if (!ok) {
        std::cerr << "FD cache incarnation, live retention, or retirement failed\n";
        return 1;
    }
    std::cout << "FD cache retains all live files, isolates incarnations, and drains retired pins\n";
    return 0;
}
