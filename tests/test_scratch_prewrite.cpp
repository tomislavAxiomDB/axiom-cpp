// ScratchPrewrite: after Run, the whole capacity is allocated AND written, so
// later direct writes below it never extend the file (no exclusive inode lock
// for extent allocation); the zeros are real; the disabled arm does nothing.
#include "scratch_prewrite.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

// Default (fallocate) and explicit prewrite modes must both leave the file
// sized and allocated to capacity; prewrite must also have written the bytes.
bool CheckPrewritten(const std::string& path, axiom::ScratchPrewrite::Mode mode) {
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT | O_CLOEXEC, 0644);
    if (fd < 0) { perror("open"); return false; }
    const uint64_t capacity = 96u << 20;   // 96 MiB: 12 chunks over 4 threads
    const auto r = axiom::ScratchPrewrite::Run(fd, capacity, 4096, mode);
    const uint64_t want_bytes = mode == axiom::ScratchPrewrite::Mode::kPrewrite ? capacity : 0;
    if (r.error != 0 || r.bytes != want_bytes || r.allocated != capacity || r.mode != mode) {
        std::cerr << "prealloc failed mode=" << axiom::ScratchPrewrite::ModeName(mode)
                  << " error=" << r.error << " bytes=" << r.bytes << " allocated=" << r.allocated << '\n';
        ::close(fd);
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) { perror("fstat"); ::close(fd); return false; }
    if (static_cast<uint64_t>(st.st_size) != capacity) {
        std::cerr << "size " << st.st_size << " != " << capacity << '\n';
        ::close(fd);
        return false;
    }
    const uint64_t allocated = axiom::ScratchPrewrite::AllocatedBytes(fd);
    if (allocated < capacity) {
        std::cerr << "allocated " << allocated << " < " << capacity << " (holes or unwritten)\n";
        ::close(fd);
        return false;
    }
    // A direct write in the middle must not change the size; a read past it
    // must return zeros.
    void* buf = nullptr;
    if (::posix_memalign(&buf, 4096, 65536) != 0) { ::close(fd); return false; }
    std::memset(buf, 0xAB, 65536);
    if (::pwrite(fd, buf, 65536, static_cast<off_t>(40u << 20)) != 65536) {
        perror("pwrite");
        std::free(buf);
        ::close(fd);
        return false;
    }
    if (::fstat(fd, &st) != 0 || static_cast<uint64_t>(st.st_size) != capacity) {
        std::cerr << "direct write below capacity extended the file\n";
        std::free(buf);
        ::close(fd);
        return false;
    }
    if (::pread(fd, buf, 4096, static_cast<off_t>(capacity - 4096)) != 4096) {
        perror("pread");
        std::free(buf);
        ::close(fd);
        return false;
    }
    for (size_t i = 0; i < 4096; ++i) {
        if (static_cast<unsigned char*>(buf)[i] != 0) {
            std::cerr << "tail is not zero\n";
            std::free(buf);
            ::close(fd);
            return false;
        }
    }
    std::free(buf);
    ::close(fd);
    return true;
}

bool CheckDisabled(const std::string& path) {
    // The mode is cached on its first read in a process, so the env-driven
    // arms run in children that set the variable before their first call.
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::setenv("AXIOM_ROUTE_SCRATCH_PREALLOC", "off", 1);
        if (axiom::ScratchPrewrite::ModeFromEnv() != axiom::ScratchPrewrite::Mode::kOff) _exit(3);
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT | O_CLOEXEC, 0644);
        if (fd < 0) _exit(2);
        const auto r = axiom::ScratchPrewrite::Run(fd, 8u << 20);
        struct stat st {};
        ::fstat(fd, &st);
        ::close(fd);
        _exit((r.bytes == 0 && r.allocated == 0 && r.error == 0 && st.st_size == 0) ? 0 : 1);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::cerr << "disabled arm wrote or resized the file\n";
        return false;
    }
    return true;
}

}  // namespace

int main() {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("axiom-scratch-prewrite-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() { std::error_code e; std::filesystem::remove_all(p, e); }
    } cleanup{dir};
    const std::string path = (dir / "scratch.route").string();
    if (!CheckDisabled(path)) return 1;
    if (std::getenv("AXIOM_ROUTE_SCRATCH_PREALLOC") == nullptr &&
        axiom::ScratchPrewrite::ModeFromEnv() != axiom::ScratchPrewrite::Mode::kFallocate) {
        std::cerr << "default mode must be fallocate\n";
        return 1;
    }
    if (!CheckPrewritten(path, axiom::ScratchPrewrite::Mode::kFallocate)) return 1;
    if (!CheckPrewritten(path, axiom::ScratchPrewrite::Mode::kPrewrite)) return 1;
    std::cout << "scratch prewrite passed\n";
    return 0;
}
