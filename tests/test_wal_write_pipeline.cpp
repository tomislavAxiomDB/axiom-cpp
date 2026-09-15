#include "wal.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

namespace io = axiom::storage;
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::string("check failed: ") + #x + " line " + std::to_string(__LINE__)); } while (0)

namespace {
constexpr size_t kBlock = 64 * 1024;
enum class Hook { Off, Block, BlockAll, Fail, PartialFail };
std::atomic<Hook> hook{Hook::Off};
std::atomic<int> physical_fd{-1};
std::atomic<off_t> data_begin{0}, selected_offset{-1};
std::atomic<bool> blocked{false}, released{false}, independent_done{false}, failed{false};
std::atomic<bool> premature_sync{false};
std::atomic<size_t> sync_calls{0};
std::atomic<size_t> blocked_arrivals{0};
std::mutex hook_mutex;
std::condition_variable hook_cv;

template<class F> bool Wait(F ready, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    const auto until = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(hook_mutex);
    while (!ready()) {
        if (hook_cv.wait_until(lock, until) == std::cv_status::timeout) return ready();
    }
    return true;
}
void Release() {
    { std::lock_guard<std::mutex> lock(hook_mutex); released = true; }
    hook_cv.notify_all();
}
void Arm(Hook next) {
    selected_offset = -1;
    blocked = false; released = false; independent_done = false; failed = false;
    premature_sync = false; sync_calls = 0;
    blocked_arrivals = 0;
    hook = next;
}
}

extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" int __real_fdatasync(int);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    const auto mode = hook.load();
    if (mode == Hook::Off || fd != physical_fd.load() || offset < data_begin.load())
        return __real_pwrite(fd, data, size, offset);
    // Header/catalog writes are not the full non-overlapping WAL jobs.
    // In the partial-error case, ExactIO retries the suffix of the selected job.
    if (mode == Hook::PartialFail && selected_offset.load() >= 0 &&
        offset == selected_offset.load() + kBlock / 2 && size == kBlock / 2) {
        failed = true; hook_cv.notify_all(); errno = EIO; return -1;
    }
    if (size != kBlock) return __real_pwrite(fd, data, size, offset);
    if (mode == Hook::BlockAll) {
        blocked = true;
        ++blocked_arrivals; hook_cv.notify_all();
        std::unique_lock<std::mutex> lock(hook_mutex);
        hook_cv.wait(lock, [] { return released.load(); });
        lock.unlock();
        return __real_pwrite(fd, data, size, offset);
    }
    off_t unset = -1;
    const bool selected = selected_offset.compare_exchange_strong(unset, offset);
    if (selected) {
        if (mode == Hook::Block) {
            blocked = true; hook_cv.notify_all();
            std::unique_lock<std::mutex> lock(hook_mutex);
            hook_cv.wait(lock, [] { return released.load(); });
        } else if (mode == Hook::Fail) {
            failed = true; hook_cv.notify_all(); errno = EIO; return -1;
        } else if (mode == Hook::PartialFail) {
            return __real_pwrite(fd, data, kBlock / 2, offset);
        }
    }
    const ssize_t result = __real_pwrite(fd, data, size, offset);
    if (mode == Hook::Block && !selected && !released.load() && result == ssize_t(size)) {
        independent_done = true; hook_cv.notify_all();
    }
    return result;
}
extern "C" int __wrap_fdatasync(int fd) {
    if (hook.load() != Hook::Off && fd == physical_fd.load()) {
        ++sync_calls;
        if (blocked.load() && !released.load()) premature_sync = true;
    }
    return __real_fdatasync(fd);
}

namespace {
struct Record {
    uint64_t sequence;
    std::vector<uint8_t> key, value;
};
Record MakeRecord(uint64_t sequence, size_t value_bytes) {
    Record record{sequence, std::vector<uint8_t>(8), std::vector<uint8_t>(value_bytes)};
    for (size_t i = 0; i < record.key.size(); ++i) record.key[7 - i] = sequence >> (8 * i);
    for (size_t i = 0; i < value_bytes; ++i) record.value[i] = (i * 37 + sequence * 11) % 251;
    return record;
}
void Little64(std::vector<uint8_t>& bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(value >> (8 * i));
}
void Varint(std::vector<uint8_t>& bytes, size_t value) {
    std::array<uint8_t, 5> groups{};
    size_t count = 0;
    do { groups[count++] = value & 127; value >>= 7; } while (value);
    while (count) { --count; bytes.push_back(groups[count] | (count ? 128 : 0)); }
}
void EncodeRecord(std::vector<uint8_t>& bytes, const Record& record) {
    Little64(bytes, record.sequence);
    Varint(bytes, record.key.size());
    bytes.insert(bytes.end(), record.key.begin(), record.key.end());
    Varint(bytes, record.value.size());
    bytes.insert(bytes.end(), record.value.begin(), record.value.end());
}
std::vector<uint8_t> Reference(const std::vector<Record>& records, bool footer) {
    std::vector<uint8_t> bytes;
    Little64(bytes, records.front().sequence);
    uint64_t maximum = 0;
    for (const auto& record : records) {
        EncodeRecord(bytes, record);
        maximum = std::max(maximum, record.sequence);
    }
    if (footer) { Little64(bytes, records.front().sequence); Little64(bytes, maximum); }
    return bytes;
}
std::error_code Append(axiom::WAL& wal, const Record& record) {
    return wal.AppendRaw(record.key.data(), record.key.size(), record.value.data(),
                         record.value.size(), record.sequence);
}
std::vector<uint8_t> Read(const std::string& path) {
    std::vector<uint8_t> bytes(io::fs::file_size(path));
    io::ifstream file(path, std::ios::binary);
    CHECK(file.good());
    if (!bytes.empty()) file.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    CHECK(file.good());
    return bytes;
}
axiom::WALConfig Config(const std::string& path) {
    axiom::WALConfig config;
    config.wal_file_path = path;
    config.max_bytes_threshold = kBlock;
    config.max_entries_threshold = 1; // each AppendRaw feeds the bounded pipeline
    return config;
}
enum class Boundary { Raw, RawSync, Flush, Duplicate, Close, ExplicitClose, Rotate };

void ConcurrencyAndBoundary(const std::string& root, Boundary boundary, unsigned id) {
    const std::string path = root + "/boundary-" + std::to_string(id) + ".wal";
    auto wal = std::make_unique<axiom::WAL>(Config(path));
    std::vector<Record> records{MakeRecord(100, 70000), MakeRecord(107, 70000), MakeRecord(103, 70000)};
    std::atomic<bool> append_done{false};
    std::error_code append_error;
    Arm(Hook::Block);
    std::thread producer([&] {
        for (const auto& record : records) if ((append_error = Append(*wal, record))) break;
        append_done = true; hook_cv.notify_all();
    });
    const bool first_blocked = Wait([] { return blocked.load(); });
    const bool second_progressed = first_blocked && Wait([] { return independent_done.load(); });
    const bool append_progressed = second_progressed && Wait([&] { return append_done.load(); });
    if (!append_progressed) {
        Release(); producer.join(); hook = Hook::Off;
        CHECK(first_blocked && second_progressed && append_progressed);
    }
    producer.join();
    if (append_error) {
        Release(); hook = Hook::Off;
        CHECK(!append_error);
    }

    std::atomic<bool> boundary_started{false}, boundary_done{false};
    std::error_code boundary_error;
    int duplicate = -1;
    std::thread fence([&] {
        boundary_started = true; hook_cv.notify_all();
        switch (boundary) {
            case Boundary::Raw: boundary_error = wal->FlushRaw(false); break;
            case Boundary::RawSync: boundary_error = wal->FlushRaw(true); break;
            case Boundary::Flush: boundary_error = wal->Flush(); break;
            case Boundary::Duplicate:
                duplicate = wal->DuplicateFileDescriptor();
                if (duplicate < 0) boundary_error = std::error_code(errno, std::system_category());
                break;
            case Boundary::Close: wal.reset(); break;
            case Boundary::ExplicitClose: boundary_error = wal->Close(); break;
            case Boundary::Rotate:
                boundary_error = wal->Close();
                if (!boundary_error) {
                    wal.reset();
                    // Rotation must not create/publish the successor before
                    // the prior file's queued writes have drained.
                    axiom::WAL next(Config(path + ".next"));
                    boundary_error = Append(next, MakeRecord(900, 73));
                    if (!boundary_error) boundary_error = next.Flush();
                }
                break;
        }
        boundary_done = true; hook_cv.notify_all();
    });
    const bool started = Wait([&] { return boundary_started.load(); });
    const bool completed_early = started && Wait([&] { return boundary_done.load(); }, std::chrono::milliseconds(50));
    const bool synced_early = premature_sync.load();
    Release(); fence.join();
    const size_t syncs = sync_calls.load();
    hook = Hook::Off;
    CHECK(started && !completed_early && !synced_early);
    CHECK(!boundary_error);
    const bool closed = boundary == Boundary::Close || boundary == Boundary::ExplicitClose ||
                        boundary == Boundary::Rotate;
    CHECK(Read(path) == Reference(records, closed));
    if (boundary == Boundary::ExplicitClose) {
        CHECK(!wal->Close()); // idempotent: never append another footer
        CHECK(Read(path) == Reference(records, true));
        CHECK(axiom::WAL::GetWritePipelineTotals().live_buffer_bytes == 0);
        wal.reset();
        CHECK(Read(path) == Reference(records, true));
    }
    if (boundary == Boundary::RawSync || boundary == Boundary::Flush || closed) CHECK(syncs > 0);
    if (duplicate >= 0) {
        CHECK(io::fsync(duplicate) == 0);
        struct stat st{}; CHECK(io::fstat(duplicate, &st) == 0);
        CHECK(uint64_t(st.st_size) == Reference(records, false).size());
        CHECK(io::close(duplicate) == 0);
    }
    if (!closed) {
        // Explicit flush exposed a partial page. Continuing the same WAL must
        // preserve that prefix while publishing the exact new tail length.
        records.push_back(MakeRecord(200, 31));
        CHECK(!Append(*wal, records.back()));
        CHECK(!wal->FlushRaw(false));
        CHECK(Read(path) == Reference(records, false));
        wal.reset();
        CHECK(Read(path) == Reference(records, true));
    }
    const auto range = axiom::WAL::ReadSequenceNumberRange(path);
    CHECK(range.first == 100 && range.second == (closed ? 107 : 200));
    if (boundary == Boundary::Rotate) {
        const std::vector<Record> next{MakeRecord(900, 73)};
        CHECK(Read(path + ".next") == Reference(next, true));
    }
    std::cout << "PASS WAL concurrent same-file writes and boundary " << id << '\n';
}

void StickyErrors(const std::string& root, Hook failure, unsigned id) {
    const std::string path = root + "/failed-" + std::to_string(id) + ".wal";
    auto wal = std::make_unique<axiom::WAL>(Config(path));
    Arm(failure);
    for (unsigned i = 0; i < 3; ++i) {
        const auto error = Append(*wal, MakeRecord(100 + i, 70000));
        if (error) { CHECK(error == std::errc::io_error); break; }
    }
    CHECK(Wait([] { return failed.load(); }));
    CHECK(wal->FlushRaw(false) == std::errc::io_error);
    CHECK(wal->FlushRaw(true) == std::errc::io_error);
    CHECK(wal->Flush() == std::errc::io_error);
    errno = 0;
    CHECK(wal->DuplicateFileDescriptor() == -1 && errno == EIO);
    CHECK(wal->WriteFooter() == std::errc::io_error);
    CHECK(Append(*wal, MakeRecord(500, 8)) == std::errc::io_error);
    // The destructor cannot return an error, but must join all workers and
    // suppress a success footer after a failed write. An error must not clear
    // merely because the injected device failure is no longer enabled.
    hook = Hook::Off;
    CHECK(wal->Flush() == std::errc::io_error);
    errno = 0; CHECK(wal->DuplicateFileDescriptor() == -1 && errno == EIO);
    CHECK(wal->Close() == std::errc::io_error);
    CHECK(wal->Close() == std::errc::io_error); // closing cannot clear the sticky error
    CHECK(axiom::WAL::GetWritePipelineTotals().live_buffer_bytes == 0);
    wal.reset();
    std::cout << "PASS sticky WAL worker error " << id << '\n';
}

void BoundedBackpressure(const std::string& root) {
    const std::string path = root + "/bounded.wal";
    auto wal = std::make_unique<axiom::WAL>(Config(path));
    std::vector<Record> records;
    for (unsigned i = 0; i < 8; ++i) records.push_back(MakeRecord(300 + i, 70000));
    std::atomic<size_t> attempted_bytes{0};
    std::atomic<bool> producer_done{false};
    std::error_code error;
    Arm(Hook::BlockAll);
    std::thread producer([&] {
        for (const auto& record : records) {
            attempted_bytes += record.value.size(); hook_cv.notify_all();
            if ((error = Append(*wal, record))) break;
        }
        producer_done = true; hook_cv.notify_all();
    });
    const bool all_four = Wait([] { return blocked_arrivals.load() >= 4; });
    const bool beyond_capacity = all_four && Wait([&] { return attempted_bytes.load() > 5 * kBlock; });
    const bool finished_early = beyond_capacity &&
        Wait([&] { return producer_done.load(); }, std::chrono::milliseconds(50));
    const size_t arrivals_before_release = blocked_arrivals.load();
    const bool synced_early = premature_sync.load();
    Release(); producer.join(); hook = Hook::Off;
    CHECK(all_four && beyond_capacity && !finished_early);
    CHECK(arrivals_before_release == 4 && !synced_early && !error);
    CHECK(!wal->Flush());
    const auto totals = axiom::WAL::GetWritePipelineTotals();
    CHECK(totals.peak_active_writers == 4);
    CHECK(totals.live_buffer_bytes == 5 * kBlock && totals.peak_buffer_bytes == 5 * kBlock);
    CHECK(totals.completed_blocks == totals.submitted_blocks);
    CHECK(Read(path) == Reference(records, false));
    wal.reset();
    CHECK(Read(path) == Reference(records, true));
    std::cout << "PASS fixed four-write backpressure beyond 320 KiB and exact drained bytes\n";
}

std::vector<Record> MultiExtent(const std::string& root) {
    std::vector<Record> records;
    for (unsigned i = 0; i < 40; ++i) records.push_back(MakeRecord(1000 + (i ^ 1), 70000 + i));
    auto wal = std::make_unique<axiom::WAL>(Config(root + "/multiextent.wal"));
    for (size_t i = 0; i < records.size(); ++i) {
        CHECK(!Append(*wal, records[i]));
        if (i % 7 == 0) {
            CHECK(!wal->FlushRaw(false));
            const std::vector<Record> prefix(records.begin(), records.begin() + i + 1);
            CHECK(Read(root + "/multiextent.wal") == Reference(prefix, false));
        }
    }
    CHECK(!wal->Flush());
    CHECK(Read(root + "/multiextent.wal") == Reference(records, false));
    wal.reset();
    CHECK(Read(root + "/multiextent.wal") == Reference(records, true));
    std::cout << "PASS WAL exact wire bytes across 64 KiB and 1 MiB boundaries\n";
    return records;
}
}

int main() {
    try {
        CHECK(::setenv("AXIOM_WAL_DIRECT", "0", 1) == 0);
        CHECK(::setenv("AXIOM_WAL_SFR", "0", 1) == 0);
        char pattern[] = "/tmp/axiom-wal-pipeline.XXXXXX";
        const char* made = ::mkdtemp(pattern); CHECK(made);
        const std::string temp = made, backing = temp + "/pool", root = temp + "/logical";
        struct Cleanup {
            std::string path;
            ~Cleanup() { hook = Hook::Off; Release(); std::error_code ignored; fs::remove_all(path, ignored); }
        } cleanup{temp};
        io::CreatePrewrittenFile(backing, 64ull << 20);
        const io::Options options{io::Backend::PrewrittenFile, backing};
        std::vector<Record> multiextent;
        {
            io::Mount mount(root, options);
            const int anchor = io::open((root + "/anchor").c_str(), O_CREAT | O_RDWR | O_EXCL);
            CHECK(anchor >= 0 && io::write(anchor, "A", 1) == 1);
            io::ReadExtent physical; CHECK(io::MapRead(anchor, 0, 1, physical));
            physical_fd = physical.fd; data_begin = physical.offset;
            CHECK(io::close(anchor) == 0);
            unsigned id = 0;
            for (Boundary boundary : {Boundary::Raw, Boundary::RawSync, Boundary::Flush,
                                      Boundary::Duplicate, Boundary::Close,
                                      Boundary::ExplicitClose, Boundary::Rotate})
                ConcurrencyAndBoundary(root, boundary, id++);
            BoundedBackpressure(root);
            StickyErrors(root, Hook::Fail, 0);
            StickyErrors(root, Hook::PartialFail, 1);
            multiextent = MultiExtent(root);
            mount.sync();
        }
        {
            io::Mount mount(root, options);
            CHECK(Read(root + "/multiextent.wal") == Reference(multiextent, true));
            const auto range = axiom::WAL::ReadSequenceNumberRange(root + "/multiextent.wal");
            CHECK(range.first == multiextent.front().sequence && range.second == 1039);
        }
        CHECK(!fs::exists(root));
        std::cout << "PASS WAL pipeline durable reopen and header/footer range\n";
    } catch (const std::exception& e) {
        hook = Hook::Off; Release();
        std::cerr << e.what() << '\n';
        return 1;
    }
}
