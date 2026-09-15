#pragma once
// Pre-size and pre-write a direct-I/O scratch file so that later writes at
// any offset below its capacity are overwrites of allocated, written extents.
//
// WHY (2026-09-06, 1B Workload E, fold under 96 scanning threads). The route
// scratch file of a fold is opened O_CREAT|O_TRUNC|O_DIRECT and grown by 24
// route workers appending 64 KiB blocks at offsets handed out by an atomic.
// Every append extends the file, and XFS serialises extent allocation and the
// i_size update on the inode lock taken EXCLUSIVE, so the workers convoy:
// /proc/<tid>/wchan showed 7-23 of 24 workers in xfs_ilock at every sample,
// the partition that ran before the file grew took 55 s and the next one
// 211 s, and the whole tier-2 fold took 300 s against 65 s on an idle device.
// The same mechanism capped SplinterDB's load at 145K/s until its store was
// pre-written. An O_DIRECT overwrite of an already written extent takes the
// inode lock SHARED, so writing the file once up front removes the convoy.
//
// MEASURED (bench/scratch_append_probe.cpp, 2026-09-07, 24 appenders of 64 KiB
// into a 4 GB file on the data XFS):
//
//   mode        idle: MB/s  p50 us | under 96 random readers: MB/s  p50 us
//   grow             561    2950   |                          444    3339
//   fallocate       1406     793   |                         1336     983
//   prewrite        1947     738   |                         2151     579
//
// fallocate alone removes ~75% of the convoy at ZERO cost: no bytes written,
// so nothing is added to a load (the up-front zero-write cost a 1B load 26 s
// and one fold 27 s when 4.1 GB of zeros had to be written under scan load at
// 153 MB/s). Writing zeros first buys the remaining 30% of append bandwidth
// but only pays off when the zeros can be written cheaply. Default is
// therefore FALLOCATE ONLY (AXIOM_ROUTE_SCRATCH_PREALLOC=fallocate); `prewrite`
// selects the zero-writing form and `off` the old growing file, both for A/B.
// (The pre-2026-09-07 AXIOM_ROUTE_SCRATCH_PREWRITE=0 spelling still means off.)
//
// Nothing here scales with item count: one aligned buffer per writer thread.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace axiom {

class ScratchPrewrite {
public:
    static constexpr size_t kChunkBytes = 8u << 20;      // one write per call
    static constexpr unsigned kPrewriteThreads = 4;

    enum class Mode : int { kOff = 0, kFallocate = 1, kPrewrite = 2 };
    static Mode ModeFromEnv() {
        static const Mode m = [] {
            const char* legacy = std::getenv("AXIOM_ROUTE_SCRATCH_PREWRITE");
            if (legacy && legacy[0] == '0') return Mode::kOff;
            if (legacy && legacy[0] == '1') return Mode::kPrewrite;
            const char* e = std::getenv("AXIOM_ROUTE_SCRATCH_PREALLOC");
            if (e == nullptr || e[0] == '\0') return Mode::kFallocate;
            if (e[0] == 'o' || e[0] == 'O' || e[0] == '0') return Mode::kOff;
            if (e[0] == 'p' || e[0] == 'P') return Mode::kPrewrite;
            return Mode::kFallocate;
        }();
        return m;
    }
    static const char* ModeName(Mode m) {
        switch (m) {
            case Mode::kOff: return "off";
            case Mode::kFallocate: return "fallocate";
            case Mode::kPrewrite: return "prewrite";
        }
        return "?";
    }
    static bool Enabled() { return ModeFromEnv() != Mode::kOff; }

    struct Result {
        uint64_t bytes = 0;        // zero bytes written (0 for fallocate/off)
        uint64_t allocated = 0;    // bytes fallocated (0 for off)
        int error = 0;             // errno of the first failure, 0 on success
        Mode mode = Mode::kOff;
    };

    // Writes `capacity` zero bytes through `fd` (an O_DIRECT descriptor) from
    // offset 0, `alignment`-aligned, after asking the filesystem to allocate
    // the range. On any failure the file is left as it is (possibly partly
    // written) and the caller proceeds exactly as before: this is a
    // performance measure, never a correctness dependency.
    static Result Run(int fd, uint64_t capacity, size_t alignment = 4096,
                      Mode mode = ModeFromEnv()) {
        Result r;
        r.mode = mode;
        if (fd < 0 || capacity == 0 || mode == Mode::kOff) return r;
        const uint64_t rounded = (capacity + alignment - 1) / alignment * alignment;
        // Allocate the whole capacity and set i_size to it: every later direct
        // write below it neither allocates nor extends, so it takes the inode
        // lock shared. Failure leaves the old growing-file behaviour.
        if (::fallocate(fd, 0, 0, static_cast<off_t>(rounded)) != 0) {
            r.error = errno;
            return r;
        }
        r.allocated = rounded;
        if (mode == Mode::kFallocate) return r;
        const unsigned threads = static_cast<unsigned>(std::max<uint64_t>(
            1, std::min<uint64_t>(kPrewriteThreads, rounded / kChunkBytes)));
        std::atomic<uint64_t> next{0};
        std::atomic<int> first_error{0};
        std::atomic<uint64_t> written{0};
        auto worker = [&] {
            void* buf = nullptr;
            if (::posix_memalign(&buf, alignment, kChunkBytes) != 0) {
                int expected = 0;
                first_error.compare_exchange_strong(expected, ENOMEM);
                return;
            }
            std::memset(buf, 0, kChunkBytes);
            for (;;) {
                const uint64_t off = next.fetch_add(kChunkBytes, std::memory_order_relaxed);
                if (off >= rounded || first_error.load(std::memory_order_relaxed) != 0) break;
                const size_t len = static_cast<size_t>(std::min<uint64_t>(kChunkBytes, rounded - off));
                size_t done = 0;
                while (done < len) {
                    const ssize_t n = ::pwrite(fd, static_cast<char*>(buf) + done, len - done,
                                               static_cast<off_t>(off + done));
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        int expected = 0;
                        first_error.compare_exchange_strong(expected, errno);
                        break;
                    }
                    if (n == 0) { int expected = 0; first_error.compare_exchange_strong(expected, EIO); break; }
                    done += static_cast<size_t>(n);
                }
                written.fetch_add(done, std::memory_order_relaxed);
                if (done < len) break;
            }
            std::free(buf);
        };
        std::vector<std::thread> pool;
        for (unsigned i = 1; i < threads; ++i) pool.emplace_back(worker);
        worker();
        for (auto& t : pool) t.join();
        r.bytes = written.load(std::memory_order_relaxed);
        r.error = first_error.load(std::memory_order_relaxed);
        return r;
    }

    // Allocated (not merely reserved) bytes of the file, from st_blocks.
    static uint64_t AllocatedBytes(int fd) {
        struct stat st {};
        if (::fstat(fd, &st) != 0) return 0;
        return static_cast<uint64_t>(st.st_blocks) * 512u;
    }
};

}  // namespace axiom
