#pragma once

// Deterministic scheduling fixture. Hold the directory-sync completion after
// a selected source's recovery metadata has been withdrawn. This leaves the
// merge claim open for topology assertions, independently of reader lifetime.
// Linked only into the tests which explicitly arm it.
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace axiom::test {
struct CompactionRetirementGate {
    inline static std::atomic<bool> active{false};
    inline static std::mutex mutex;
    inline static std::condition_variable changed;
    inline static std::string vpmeta, runmeta;
    inline static uint64_t generation = 0, released = 0;
    inline static thread_local uint64_t retiring_generation = 0;

    static void Arm(const std::string& directory, const std::string& bucket) {
        std::lock_guard<std::mutex> lock(mutex);
        if (active.load(std::memory_order_relaxed))
            throw std::runtime_error("overlapping compaction inspection gates");
        vpmeta = directory + '/' + bucket + ".vpmeta";
        runmeta = directory + '/' + bucket + ".rmeta";
        ++generation;
        active.store(true, std::memory_order_release);
    }
    static void Release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = generation;
        active.store(false, std::memory_order_release);
        changed.notify_all();
    }
    static void AfterSync(int fd) {
        if (!active.load(std::memory_order_acquire)) return;
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) return;
        std::unique_lock<std::mutex> lock(mutex);
        if (!active.load(std::memory_order_relaxed) || retiring_generation != generation ||
            ::access(vpmeta.c_str(), F_OK) == 0 || ::access(runmeta.c_str(), F_OK) == 0) return;
        const uint64_t held = generation;
        changed.wait(lock, [held] { return released >= held; });
    }
    static void AfterRemove(const std::filesystem::path& path) {
        if (!active.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lock(mutex);
        if (active.load(std::memory_order_relaxed) &&
            (path == vpmeta || path == runmeta)) retiring_generation = generation;
    }
};
} // namespace axiom::test

extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
    const int result = __real_fsync(fd);
    if (result == 0) axiom::test::CompactionRetirementGate::AfterSync(fd);
    return result;
}

// libstdc++'s error_code remove overload is the Directory backend boundary.
// Interposition identifies the retiring coordinator; another flush's directory
// sync must remain independent while the selected merge is held for inspection.
extern "C" bool RealFilesystemRemove(const std::filesystem::path&, std::error_code&)
    asm("__real__ZNSt10filesystem6removeERKNS_7__cxx114pathERSt10error_code");
extern "C" bool WrappedFilesystemRemove(const std::filesystem::path&, std::error_code&)
    asm("__wrap__ZNSt10filesystem6removeERKNS_7__cxx114pathERSt10error_code");
extern "C" bool WrappedFilesystemRemove(const std::filesystem::path& path, std::error_code& error) {
    const bool removed = RealFilesystemRemove(path, error);
    if (removed && !error) axiom::test::CompactionRetirementGate::AfterRemove(path);
    return removed;
}
