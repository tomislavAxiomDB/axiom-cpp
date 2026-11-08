#include "storage_io.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <unistd.h>
#include <linux/fs.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>

namespace axiom::storage {
namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kUnit = 1ull << 20;
constexpr uint64_t kMinimumCapacity = 64 * kUnit;
constexpr uint64_t kMagic = 0x314c4f4f504d5841ull; // AXMPOOL1
constexpr uint64_t kFrameMagic = 0x31474f4c4d5841ull;
constexpr int kVirtualBase = 1 << 28;
// Split the existing integer descriptor namespace into two 16-bit indices.
// The old first block remains inline; additional blocks exist only when live
// descriptors exhaust the allocated slots. This is an address representation,
// not a workload-dependent descriptor limit or a new cache/memory setting.
constexpr unsigned kHandleBlockBits = std::numeric_limits<uint16_t>::digits;
constexpr size_t kHandlesPerBlock = size_t{1} << kHandleBlockBits;
constexpr size_t kHandleNamespaceSize =
    size_t{std::numeric_limits<int>::max()} - kVirtualBase + 1;
constexpr size_t kHandleBlocks = kHandleNamespaceSize / kHandlesPerBlock;
static_assert(kHandleNamespaceSize % kHandlesPerBlock == 0);
constexpr size_t kWriteTailBudgetBytes = 1u << 20;
std::atomic<size_t> write_tail_bytes{0};

[[noreturn]] void Fail(int error, const std::string& what) {
    throw std::system_error(error, std::system_category(), what);
}
uint64_t Round(uint64_t n, uint64_t alignment = kPage) {
    if (n > UINT64_MAX - alignment + 1) Fail(EOVERFLOW, "pool size overflow");
    return (n + alignment - 1) / alignment * alignment;
}
// Stable on-disk checksum, independent of native struct padding and libraries.
uint64_t Checksum(const void* data, size_t bytes) {
    const auto* p = static_cast<const unsigned char*>(data);
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < bytes; ++i) { hash ^= p[i]; hash *= 1099511628211ull; }
    return hash;
}
void Put64(std::vector<char>& b, uint64_t x) {
    for (unsigned i = 0; i < 8; ++i) b.push_back(static_cast<char>(x >> (8 * i)));
}
uint64_t Get64(const char*& p, const char* end) {
    if (end - p < 8) Fail(EILSEQ, "truncated pool catalog");
    uint64_t x = 0;
    for (unsigned i = 0; i < 8; ++i) x |= uint64_t(static_cast<unsigned char>(*p++)) << (8 * i);
    return x;
}
struct Aligned {
    explicit Aligned(size_t bytes) : size(Round(bytes)) {
        void* allocation = nullptr;
        if (::posix_memalign(&allocation, kPage, size) != 0) Fail(ENOMEM, "pool aligned buffer");
        data = static_cast<char*>(allocation);
    }
    ~Aligned() { std::free(data); }
    Aligned(const Aligned&) = delete;
    char* data;
    size_t size;
};
void ExactIO(int fd, void* buffer, size_t bytes, uint64_t offset, bool writing) {
    size_t done = 0;
    while (done < bytes) {
        const ssize_t n = writing ? ::pwrite(fd, static_cast<char*>(buffer) + done, bytes - done, offset + done)
                                  : ::pread(fd, static_cast<char*>(buffer) + done, bytes - done, offset + done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) Fail(n < 0 ? errno : EIO, writing ? "pool pwrite" : "pool pread");
        done += static_cast<size_t>(n);
    }
}
void Durable(int fd) {
    int result;
    do { result = ::fdatasync(fd); } while (result != 0 && errno == EINTR);
    if (result != 0) Fail(errno, "pool fdatasync");
}
// Discover the effective request limit without opening or changing the device.
// A directory that has not been created yet inherits its nearest existing
// ancestor's backing device. Virtual/network filesystems may expose no limit.
size_t MaximumTransferBytes(std::filesystem::path path) {
    struct ::stat st{};
    for (;;) {
        if (::stat(path.c_str(), &st) == 0) break;
        if (errno != ENOENT) return 0;
        const auto parent = path.parent_path();
        if (parent.empty() || parent == path) return 0;
        path = parent;
    }
    const dev_t device = S_ISBLK(st.st_mode) ? st.st_rdev : st.st_dev;
    std::error_code ec;
    auto sys = std::filesystem::canonical(
        "/sys/dev/block/" + std::to_string(major(device)) + ":" +
        std::to_string(minor(device)), ec);
    if (ec) return 0;
    // A partition inherits the containing disk's queue limits.
    if (std::filesystem::exists(sys / "partition", ec) && !ec)
        sys = sys.parent_path();
    std::ifstream input(sys / "queue/max_sectors_kb");
    uint64_t kib = 0;
    if (!(input >> kib) || kib == 0 ||
        kib > std::numeric_limits<size_t>::max() / 1024)
        return 0;
    return static_cast<size_t>(kib * 1024);
}
void CrashPoint(const char* point) {
    const char* selected = std::getenv("AXIOM_TEST_STORAGE_CRASH");
    if (selected && std::strcmp(selected, point) == 0) ::_exit(86);
}
struct OwnedFd {
    int fd = -1;
    ~OwnedFd() { if (fd >= 0) ::close(fd); }
};

// Extents are recycled without zero-writing them. Unwritten 4 KiB pages read
// as zero until a completed write publishes their validity. This permits
// out-of-order, disjoint writes to one scratch file without a gap-zeroing pass
// that could overwrite another producer's data. This is storage metadata, not
// part of the TRLMap or its per-entry/transient-memory representation.
struct Allocation {
    uint32_t physical = 0;
    std::array<uint64_t, 4> valid{};
    bool Valid(unsigned page) const { return (valid[page / 64] >> (page % 64)) & 1; }
    unsigned RunEnd(unsigned page, bool value) const {
        for (; page < 256; page = (page / 64 + 1) * 64) {
            const uint64_t different = (value ? ~valid[page / 64] : valid[page / 64]) &
                                       (UINT64_MAX << (page % 64));
            if (different) return (page / 64) * 64 + __builtin_ctzll(different);
        }
        return 256;
    }
    bool Set(unsigned begin, unsigned end, bool value) {
        bool changed = false;
        while (begin < end) {
            const unsigned stop = std::min(end, (begin / 64 + 1) * 64);
            const uint64_t mask = (UINT64_MAX << (begin % 64)) &
                                  (UINT64_MAX >> (63 - ((stop - 1) % 64)));
            auto& word = valid[begin / 64];
            const auto next = value ? word | mask : word & ~mask;
            changed |= next != word; word = next; begin = stop;
        }
        return changed;
    }
};

struct Inode {
    uint64_t id = 0;
    // Aligned disjoint writers share the gate. Only append, partial-page RMW,
    // and truncate require exclusivity. Neither the map nor allocator mutex
    // is held across data I/O; scratch producers AND consumers stay concurrent.
    std::shared_mutex write_mutex;
    // Every mutation attempt advances this BEFORE data I/O, including a write
    // that later fails after changing physical bytes. Shared aligned writers
    // only increment this atomic: they never touch a description's tail or
    // acquire an exclusive gate. The gate orders it against partial-page RMW.
    std::atomic<uint64_t> write_generation{0};
    mutable std::shared_mutex data_mutex;
    uint64_t size = 0;
    std::vector<Allocation> units;
    std::string name;
    bool directory = false;
    uint64_t revision = 0;
    uint64_t durable_revision = 0;
    size_t descriptions = 0;
    std::weak_ptr<Inode> pin_owner; // truncated extents retain async-read pins
};

class Volume : public std::enable_shared_from_this<Volume> {
public:
    explicit Volume(const Options& options, int owned_fd = -1) {
        int flags = O_RDWR | O_DIRECT | O_CLOEXEC | O_NOFOLLOW;
        if (options.backend == Backend::RawDevice) flags |= O_EXCL;
        fd.fd = owned_fd >= 0 ? owned_fd : ::open(options.path.c_str(), flags);
        if (fd.fd < 0) Fail(errno, "open pool " + options.path);
        struct ::stat st{};
        if (::fstat(fd.fd, &st) != 0) Fail(errno, "stat pool");
        const bool raw = options.backend == Backend::RawDevice;
        if ((raw && !S_ISBLK(st.st_mode)) || (!raw && !S_ISREG(st.st_mode)))
            Fail(EINVAL, "pool backing type does not match selected backend");
        // A regular file needs an advisory owner lock. Raw devices already
        // have a kernel block-device claim from O_EXCL; layering flock on top
        // also collides with unrelated shared device-probe locks on reopen.
        if (!raw) {
            if (::flock(fd.fd, LOCK_EX | LOCK_NB) != 0) Fail(errno, "pool already open");
            advisory_locked = true;
        }
        if (raw) {
            if (::ioctl(fd.fd, BLKGETSIZE64, &capacity) != 0) Fail(errno, "block capacity");
            int sector = 0;
            if (::ioctl(fd.fd, BLKSSZGET, &sector) != 0 || sector <= 0 || kPage % sector)
                Fail(EINVAL, "block logical sector must divide 4096");
        } else {
            capacity = static_cast<uint64_t>(st.st_size);
        }
    }
    ~Volume() {
        // Logical handles keep Volume alive through every outstanding read.
        // Release the advisory owner lock explicitly once they are gone:
        // io_uring may retain a kernel file reference briefly after close(2).
        if (advisory_locked) (void)::flock(fd.fd, LOCK_UN);
    }

    void Geometry(uint64_t requested) {
        if (requested < kMinimumCapacity || requested % kUnit || requested > capacity)
            Fail(EINVAL, "pool capacity must be >=64 MiB and MiB-aligned");
        capacity = requested;
        bank_bytes = Round(std::clamp<uint64_t>(capacity / 128, 4 * kUnit, 128 * kUnit), kUnit);
        data_start = Round(kPage + 2 * bank_bytes, kUnit);
        const uint64_t count = (capacity - data_start) / kUnit;
        if (!count || count > UINT32_MAX) Fail(EFBIG, "pool extent count");
        unit_count = static_cast<uint32_t>(count);
        used.assign((count + 63) / 64, 0);
    }
    void Format() {
        Geometry(capacity - capacity % kUnit);
        // A new format restarts the epoch counter. Invalidate the ENTIRE old
        // journal, not just its heads: otherwise an old tail with matching
        // epoch/sequence can follow the shorter new log on a later reopen.
        // This bounded metadata initialization occurs only at explicit format,
        // never on ordinary extent allocation or during benchmark load.
        Aligned zero(4 * kUnit); std::memset(zero.data, 0, zero.size);
        for (uint64_t at = 0; at < 2 * bank_bytes; at += zero.size)
            ExactIO(fd.fd, zero.data, std::min<uint64_t>(zero.size, 2 * bank_bytes - at), kPage + at, true);
        Durable(fd.fd);
        std::vector<char> header;
        Put64(header, kMagic); Put64(header, 2); Put64(header, capacity);
        Put64(header, bank_bytes); Put64(header, data_start); Put64(header, kUnit);
        Put64(header, Checksum(header.data(), header.size()));
        std::memset(zero.data, 0, zero.size);
        std::memcpy(zero.data, header.data(), header.size());
        ExactIO(fd.fd, zero.data, kPage, 0, true);
        Durable(fd.fd);
        auto root = std::make_shared<Inode>();
        root->id = next_id++; root->name = "."; root->directory = true;
        nodes[root->id] = root; names[root->name] = root;
        Dirty(*root);
        Sync(true);
    }

    // Frame payload: [count, {id, revision, size, directory, name_length,
    // unit_count, name_bytes, allocation...}...]. Empty name is a tombstone.
    // A dense/prefix allocation uses 8 bytes (physical id + valid-page count).
    // Sparse allocations carry an additional 32-byte validity bitmap.
    void EncodeNode(std::vector<char>& out, const Inode& node, uint64_t append_end = 0) {
        Put64(out, node.id); Put64(out, node.revision); Put64(out, std::max(node.size, append_end));
        Put64(out, node.directory); Put64(out, node.name.size());
        Put64(out, node.name.empty() ? 0 : node.units.size());
        out.insert(out.end(), node.name.begin(), node.name.end());
        uint64_t offset = 0;
        if (!node.name.empty()) for (const auto& original : node.units) {
            auto unit = original;
            if (offset < append_end)
                unit.Set(0, std::min<uint64_t>(kUnit, append_end - offset) / kPage, true);
            offset += kUnit;
            const unsigned prefix = unit.RunEnd(0, true);
            const bool dense = unit.RunEnd(prefix, false) == 256;
            Put64(out, unit.physical | (uint64_t(dense ? prefix : UINT32_MAX) << 32));
            if (!dense) for (auto word : unit.valid) Put64(out, word);
        }
    }
    void Decode(const std::vector<char>& payload, bool full) {
        if (full) { nodes.clear(); names.clear(); }
        const char* p = payload.data(); const char* end = p + payload.size();
        const uint64_t count = Get64(p, end);
        if (count > payload.size() / 48) Fail(EILSEQ, "pool catalog node count");
        for (uint64_t i = 0; i < count; ++i) {
            auto n = std::make_shared<Inode>();
            n->id = Get64(p, end); n->revision = Get64(p, end);
            n->durable_revision = n->revision;
            n->size = Get64(p, end); const uint64_t dir = Get64(p, end);
            const uint64_t name_bytes = Get64(p, end), extents = Get64(p, end);
            if (!n->id || dir > 1 || name_bytes > 4096 || name_bytes > uint64_t(end - p) ||
                extents > unit_count || extents > uint64_t(end - p - name_bytes) / 8)
                Fail(EILSEQ, "invalid pool inode");
            n->directory = dir;
            n->name.assign(p, name_bytes); p += name_bytes;
            for (uint64_t j = 0; j < extents; ++j) {
                const uint64_t packed = Get64(p, end);
                Allocation unit; unit.physical = static_cast<uint32_t>(packed);
                const uint32_t prefix = packed >> 32;
                if (unit.physical >= unit_count || (prefix > 256 && prefix != UINT32_MAX))
                    Fail(EILSEQ, "pool extent out of bounds");
                if (prefix == UINT32_MAX) for (auto& word : unit.valid) word = Get64(p, end);
                else unit.Set(0, prefix, true);
                n->units.push_back(unit);
            }
            if (!n->name.empty() && n->size > n->units.size() * kUnit)
                Fail(EILSEQ, "pool size exceeds allocation");
            if (n->id == UINT64_MAX) Fail(EILSEQ, "pool inode id overflow");
            next_id = std::max(next_id, n->id + 1);
            revision = std::max(revision, n->revision);
            nodes[n->id] = n;
        }
        if (p != end) Fail(EILSEQ, "pool catalog trailing bytes");
    }
    struct Frame {
        uint64_t epoch = 0, sequence = 0, length = 0, full = 0;
        std::vector<char> payload;
    };
    bool ReadFrame(uint64_t bank, uint64_t position, Frame& frame) {
        if (position + kPage > bank_bytes) return false;
        Aligned first(kPage);
        ExactIO(fd.fd, first.data, kPage, kPage + bank * bank_bytes + position, false);
        const char* p = first.data; const char* end = p + kPage;
        if (Get64(p, end) != kFrameMagic) return false;
        frame.epoch = Get64(p, end); frame.sequence = Get64(p, end);
        frame.length = Get64(p, end); frame.full = Get64(p, end);
        const uint64_t checksum = Get64(p, end), header_sum = Get64(p, end);
        if (header_sum != Checksum(first.data, 48) || frame.full > 1 ||
            frame.length < 8 || frame.length > bank_bytes - position - kPage)
            return false;
        Aligned body(frame.length);
        if (position + kPage + body.size > bank_bytes) return false;
        ExactIO(fd.fd, body.data, body.size, kPage + bank * bank_bytes + position + kPage, false);
        if (Checksum(body.data, frame.length) != checksum) return false;
        frame.payload.assign(body.data, body.data + frame.length);
        return true;
    }
    void Load() {
        Aligned header(kPage); ExactIO(fd.fd, header.data, kPage, 0, false);
        const char* p = header.data; const char* end = p + kPage;
        if (Get64(p, end) != kMagic || Get64(p, end) != 2)
            Fail(EINVAL, "not an Axiom pool; use the explicit storage formatting tool");
        const auto bytes = Get64(p, end), bank = Get64(p, end), start = Get64(p, end), unit = Get64(p, end);
        const auto checksum = Get64(p, end);
        if (checksum != Checksum(header.data, 48) || unit != kUnit)
            Fail(EILSEQ, "invalid pool superblock");
        Geometry(bytes);
        if (bank != bank_bytes || start != data_start) Fail(EILSEQ, "invalid pool geometry");
        Frame heads[2];
        const bool valid0 = ReadFrame(0, 0, heads[0]) && heads[0].full == 1 && heads[0].sequence == 0;
        const bool valid1 = ReadFrame(1, 0, heads[1]) && heads[1].full == 1 && heads[1].sequence == 0;
        if (!valid0 && !valid1) Fail(EILSEQ, "no complete pool catalog checkpoint");
        active_bank = !valid0 || (valid1 && heads[1].epoch > heads[0].epoch) ? 1 : 0;
        epoch = heads[active_bank].epoch;
        Decode(heads[active_bank].payload, true);
        position = kPage + Round(heads[active_bank].length);
        sequence = 1;
        Frame frame;
        while (ReadFrame(active_bank, position, frame) && frame.epoch == epoch &&
               frame.sequence == sequence && frame.full == 0) {
            Decode(frame.payload, false);
            position += kPage + Round(frame.length); ++sequence;
        }
        std::vector<uint64_t> dead;
        for (const auto& pair : nodes) {
            const auto& n = pair.second;
            if (n->name.empty()) { dead.push_back(n->id); continue; }
            if (!names.emplace(n->name, n).second) Fail(EILSEQ, "duplicate pool filename");
            for (const auto& u : n->units) {
                if (Used(u.physical)) Fail(EILSEQ, "overlapping live pool extents");
                SetUsed(u.physical, true);
            }
        }
        for (auto id : dead) nodes.erase(id);
        if (!names.count(".") || !names.at(".")->directory) Fail(EILSEQ, "missing pool root");
        // Never append behind a torn tail: rotate to a fresh epoch first.
        Sync(true);
    }
    void Dirty(Inode& n) { n.revision = ++revision; dirty.insert(n.id); }
    bool Used(uint32_t u) const { return (used[u / 64] >> (u % 64)) & 1; }
    void SetUsed(uint32_t u, bool value) {
        const uint64_t mask = 1ull << (u % 64);
        if (value) {
            used[u / 64] |= mask;
            ++allocated;
            // Same allocator lock as the bitmap/count (or unpublished Load).
            // Record every reservation, even if it is freed between Stats()
            // calls. Retirement and rollback never lower the high-water mark.
            peak_allocated = std::max(peak_allocated, allocated);
        }
        else { used[u / 64] &= ~mask; --allocated; }
    }
    uint32_t Allocate() {
        if (allocated == unit_count) Fail(ENOSPC, "Axiom pool full");
        // Word-skipping next-fit; no rescan of all occupied units per append.
        for (uint64_t scanned = 0; scanned < uint64_t(unit_count) + 64;) {
            if (cursor >= unit_count) cursor = 0;
            const uint64_t bits = used[cursor / 64] | ((1ull << (cursor % 64)) - 1);
            if (bits == UINT64_MAX) {
                const uint32_t skip = 64 - cursor % 64; cursor += skip; scanned += skip; continue;
            }
            const uint32_t u = (cursor / 64) * 64 + static_cast<uint32_t>(__builtin_ctzll(~bits));
            if (u >= unit_count) { scanned += unit_count - cursor; cursor = 0; continue; }
            cursor = u + 1; SetUsed(u, true); return u;
        }
        Fail(ENOSPC, "Axiom pool allocator exhausted");
    }
    void ReclaimLocked() {
        for (auto it = retired.begin(); it != retired.end();) {
            auto found = nodes.find(*it);
            if (found == nodes.end()) { it = retired.erase(it); continue; }
            auto& n = *found->second;
            const auto owner = n.pin_owner.lock();
            if (n.name.empty() && n.descriptions == 0 &&
                (!owner || owner->descriptions == 0) && n.durable_revision >= n.revision) {
                for (const auto& unit : n.units) SetUsed(unit.physical, false);
                nodes.erase(found);
                it = retired.erase(it);
            } else ++it;
        }
    }
    // Caller pins the mapping with data_mutex or the catalog mutex. A clean
    // complete prefix is already represented by the durable catalog: do not
    // force another metadata record when another sync won the race.
    static bool HasPrefix(const Inode& node, uint64_t end) {
        if (node.size < end) return false;
        for (uint64_t at = 0; at < end; at += kUnit) {
            const auto pages = std::min<uint64_t>(kUnit, end - at) / kPage;
            if (node.units.at(at / kUnit).RunEnd(0, true) < pages) return false;
        }
        return true;
    }
    void Sync(bool force_checkpoint = false, Inode* append_node = nullptr,
              uint64_t append_end = 0, int (*complete)(void*) noexcept = nullptr,
              void* context = nullptr) {
        std::lock_guard<std::mutex> commit(commit_mutex);
        std::vector<char> payload;
        std::vector<std::pair<std::shared_ptr<Inode>, uint64_t>> captured;
        bool full = force_checkpoint || epoch == 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto capture = [&](bool all) {
                payload.clear(); captured.clear();
                const bool extra = append_node && !dirty.count(append_node->id) &&
                                   !HasPrefix(*append_node, append_end);
                Put64(payload, all ? nodes.size() : dirty.size() + extra);
                const auto add = [&](const std::shared_ptr<Inode>& n) {
                    EncodeNode(payload, *n, n.get() == append_node ? append_end : 0);
                    captured.emplace_back(n, n->revision);
                };
                if (all) {
                    for (const auto& item : nodes) add(item.second);
                } else {
                    for (auto id : dirty) add(nodes.at(id));
                    if (extra) add(nodes.at(append_node->id));
                }
            };
            capture(full);
            if (!full && position + kPage + Round(payload.size()) > bank_bytes) { full = true; capture(true); }
            if (kPage + Round(payload.size()) > bank_bytes) Fail(ENOSPC, "Axiom pool catalog capacity exhausted");
        }
        // Data precedes catalog publication. No catalog/allocator/data-file
        // mutex is held across either barrier or the catalog write.
        if (!append_node) Durable(fd.fd);
        if (captured.empty() && !full) {
            if (append_node) {
                if (const int error = complete(context)) Fail(error, "pool append completion");
                Durable(fd.fd);
            }
            return;
        }
        if (!append_node) CrashPoint("after-data-sync");
        const uint64_t next_epoch = full ? epoch + 1 : epoch;
        const uint64_t next_bank = full ? 1 - active_bank : active_bank;
        const uint64_t next_position = full ? 0 : position;
        const uint64_t next_sequence = full ? 0 : sequence;
        Aligned body(payload.size()); std::memset(body.data, 0, body.size);
        std::memcpy(body.data, payload.data(), payload.size());
        // Body first; header publishes its checksum and epoch. The old bank
        // remains intact until the complete new checkpoint reaches disk.
        const uint64_t base = kPage + next_bank * bank_bytes + next_position;
        ExactIO(fd.fd, body.data, body.size, base + kPage, true);
        CrashPoint("after-catalog-body");
        if (append_node) {
            // The private body can overlap aligned data writes. No publishing
            // header is issued until every promised byte is actually present.
            // Neither inode mapping nor allocator locks span this wait or I/O.
            if (const int error = complete(context)) Fail(error, "pool append completion");
            {
                std::shared_lock<std::shared_mutex> lock(append_node->data_mutex);
                if (!HasPrefix(*append_node, append_end))
                    Fail(EIO, "incomplete pool append prefix");
            }
            Durable(fd.fd); // both completed data and the private body
            CrashPoint("after-data-sync");
        }
        std::vector<char> fields;
        Put64(fields, kFrameMagic); Put64(fields, next_epoch); Put64(fields, next_sequence);
        Put64(fields, payload.size()); Put64(fields, full); Put64(fields, Checksum(payload.data(), payload.size()));
        Put64(fields, Checksum(fields.data(), fields.size()));
        Aligned header(kPage); std::memset(header.data, 0, header.size);
        std::memcpy(header.data, fields.data(), fields.size());
        const char* crash = std::getenv("AXIOM_TEST_STORAGE_CRASH");
        if (crash && std::strcmp(crash, "torn-catalog-header") == 0) header.data[48] ^= 1;
        ExactIO(fd.fd, header.data, kPage, base, true);
        CrashPoint("torn-catalog-header");
        CrashPoint("after-catalog-header");
        Durable(fd.fd);
        CrashPoint("after-catalog-sync");
        {
            std::lock_guard<std::mutex> lock(mutex);
            epoch = next_epoch; active_bank = next_bank;
            position = next_position + kPage + body.size; sequence = next_sequence + 1;
            ++commits; if (full) ++checkpoints;
            for (const auto& c : captured) {
                c.first->durable_revision = c.second;
                if (c.first->revision == c.second) dirty.erase(c.first->id);
            }
            ReclaimLocked();
        }
    }
    PoolStats Stats() const {
        std::lock_guard<std::mutex> lock(mutex);
        PoolStats s; s.capacity_bytes = capacity; s.usable_bytes = unit_count * kUnit;
        s.allocated_bytes = allocated * kUnit; s.allocator_bytes = used.capacity() * sizeof(uint64_t);
        s.peak_allocated_bytes = peak_allocated * kUnit;
        s.reserved_bytes = capacity - s.usable_bytes;
        s.peak_occupied_bytes = s.peak_allocated_bytes + s.reserved_bytes;
        s.catalog_commits = commits; s.catalog_checkpoints = checkpoints;
        s.write_tail_bytes = tail_bytes.load(std::memory_order_relaxed);
        for (const auto& item : nodes) {
            const auto& n = *item.second;
            s.allocator_bytes += n.units.capacity() * sizeof(Allocation);
            if (n.name.empty()) s.retired_pinned_bytes += n.units.size() * kUnit;
            else if (!n.directory) { ++s.files; s.logical_bytes += n.size; }
        }
        return s;
    }

    OwnedFd fd;
    bool advisory_locked = false;
    uint64_t capacity = 0, bank_bytes = 0, data_start = 0;
    uint32_t unit_count = 0, cursor = 0;
    uint64_t allocated = 0, peak_allocated = 0, next_id = 1, revision = 0;
    uint64_t epoch = 0, active_bank = 1, position = 0, sequence = 0;
    uint64_t commits = 0, checkpoints = 0;
    std::atomic<size_t> tail_bytes{0};
    mutable std::mutex mutex;
    std::mutex commit_mutex;
    std::vector<uint64_t> used;
    std::unordered_map<uint64_t, std::shared_ptr<Inode>> nodes;
    std::map<std::string, std::shared_ptr<Inode>> names;
    std::unordered_set<uint64_t> dirty;
    std::unordered_set<uint64_t> retired;
};

std::mutex mounts_mutex;
std::map<std::string, std::shared_ptr<Volume>> mounts;
std::string Absolute(const std::filesystem::path& p) {
    auto s = std::filesystem::absolute(p).lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}
bool Within(const std::string& path, const std::string& root) {
    return path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/');
}
std::shared_ptr<Volume> FindVolume(const std::filesystem::path& path, std::string* relative = nullptr) {
    const auto absolute = Absolute(path);
    std::lock_guard<std::mutex> lock(mounts_mutex);
    for (const auto& item : mounts) if (Within(absolute, item.first)) {
        if (relative) *relative = absolute == item.first ? "." : absolute.substr(item.first.size() + 1);
        return item.second;
    }
    return {};
}
// A copy of one already-written physical page, NOT delayed writeback or a Get
// cache. A process-wide CAS budget makes optional storage bounded even with
// many independently opened files/pools. Failure to reserve/allocate falls back
// to the original physical RMW read; it must never make a write fail.
struct WriteTail {
    explicit WriteTail(Volume& owner) : volume(owner) {}
    ~WriteTail() {
        volume.tail_bytes.fetch_sub(kPage, std::memory_order_relaxed);
        write_tail_bytes.fetch_sub(kPage, std::memory_order_relaxed);
    }
    static std::unique_ptr<WriteTail> TryCreate(Volume& volume) {
        size_t used = write_tail_bytes.load(std::memory_order_relaxed);
        do {
            if (used > kWriteTailBudgetBytes - kPage) return {};
        } while (!write_tail_bytes.compare_exchange_weak(
            used, used + kPage, std::memory_order_relaxed));
        std::unique_ptr<WriteTail> result(new (std::nothrow) WriteTail(volume));
        if (!result) write_tail_bytes.fetch_sub(kPage, std::memory_order_relaxed);
        else volume.tail_bytes.fetch_add(kPage, std::memory_order_relaxed);
        return result;
    }
    Volume& volume; // Description destroys the tail before its volume reference.
    uint64_t generation = 0; // zero is invalid; counters never approach wrapping
    uint64_t page = 0;       // logical page offset; inode identity is Description
    std::array<char, kPage> bytes;
};

struct Description {
    std::shared_ptr<Volume> volume;
    std::shared_ptr<Inode> node;
    int flags = 0;
    std::mutex offset_mutex;
    off_t offset = 0;
    bool counted = false;
    // Only the inode's EXCLUSIVE write gate may access this pointer/content.
    // dup shares it; independently opened descriptions invalidate by generation.
    std::unique_ptr<WriteTail> tail;
    ~Description() {
        if (!counted) return;
        std::lock_guard<std::mutex> lock(volume->mutex);
        --node->descriptions;
        if (node->name.empty() && node->descriptions == 0 && node->durable_revision >= node->revision) {
            for (const auto& u : node->units) volume->SetUsed(u.physical, false);
            volume->retired.erase(node->id); volume->nodes.erase(node->id);
        }
        if (node->descriptions == 0) volume->ReclaimLocked();
    }
};
struct Handle { std::shared_ptr<Description> description; };
using HandleBlock = std::array<std::atomic<Handle*>, kHandlesPerBlock>;
HandleBlock handles{};
struct OverflowHandles {
    // Published blocks never move or disappear while callers can use a
    // descriptor. Thus lookup/close need no registry lock or copied ownership.
    std::array<std::atomic<HandleBlock*>, kHandleBlocks - 1> blocks{};
    ~OverflowHandles() {
        for (auto& block : blocks) delete block.load(std::memory_order_relaxed);
    }
} overflow_handles;
std::mutex handles_mutex;
size_t handle_cursor = 0;
size_t handle_capacity = kHandlesPerBlock; // guarded by handles_mutex
std::atomic<Handle*>& HandleSlot(size_t index) {
    if (index < kHandlesPerBlock) return handles[index];
    if (index >= kHandleNamespaceSize) Fail(EBADF, "pool descriptor");
    auto* block = overflow_handles.blocks[(index >> kHandleBlockBits) - 1]
                      .load(std::memory_order_acquire);
    if (!block) Fail(EBADF, "unallocated pool descriptor");
    return (*block)[index & (kHandlesPerBlock - 1)];
}
Handle* Lookup(int fd) {
    const uint32_t index = static_cast<uint32_t>(fd - kVirtualBase);
    Handle* h = HandleSlot(index).load(std::memory_order_acquire);
    if (!h) Fail(EBADF, "closed pool descriptor");
    return h;
}
int Install(std::shared_ptr<Description> d) {
    auto h = std::make_unique<Handle>(); h->description = std::move(d);
    std::lock_guard<std::mutex> lock(handles_mutex);
    for (size_t i = 0; i < handle_capacity; ++i) {
        const size_t at = handle_cursor++;
        if (handle_cursor == handle_capacity) handle_cursor = 0;
        auto& slot = HandleSlot(at);
        if (!slot.load(std::memory_order_relaxed)) {
            slot.store(h.release(), std::memory_order_release);
            return kVirtualBase + static_cast<int>(at);
        }
    }
    if (handle_capacity == kHandleNamespaceSize)
        Fail(EMFILE, "Axiom pool descriptor namespace exhausted");
    // Allocate and initialize privately. Failure leaves every published slot,
    // the capacity and the existing open descriptions unchanged.
    auto block = std::make_unique<HandleBlock>();
    for (auto& slot : *block) slot.store(nullptr, std::memory_order_relaxed);
    (*block)[0].store(h.release(), std::memory_order_relaxed);
    const size_t at = handle_capacity;
    overflow_handles.blocks[(at >> kHandleBlockBits) - 1]
        .store(block.release(), std::memory_order_release);
    handle_capacity += kHandlesPerBlock;
    handle_cursor = at + 1;
    return kVirtualBase + static_cast<int>(at);
}
template<class F> auto Posix(F&& f) -> decltype(f()) {
    try { return f(); }
    catch (const std::system_error& e) { errno = e.code().value(); return -1; }
    catch (const std::bad_alloc&) { errno = ENOMEM; return -1; }
}
uint64_t Physical(const Volume& v, uint32_t unit) { return v.data_start + uint64_t(unit) * kUnit; }
void Bounds(off_t offset, size_t bytes) {
    if (offset < 0 || bytes > uint64_t(INT64_MAX) - static_cast<uint64_t>(offset))
        Fail(EINVAL, "pool I/O offset overflow");
}
ReadExtent MapLocked(const Description& d, off_t offset, size_t bytes) {
    Bounds(offset, bytes);
    const auto& n = *d.node;
    ReadExtent mapped{d.volume->fd.fd, 0, 0};
    if (uint64_t(offset) >= n.size || bytes == 0) return mapped;
    size_t index = static_cast<uint64_t>(offset) / kUnit;
    const uint64_t within = static_cast<uint64_t>(offset) % kUnit;
    mapped.offset = Physical(*d.volume, n.units.at(index).physical) + within;
    mapped.zero = !n.units[index].Valid(within / kPage);
    const uint64_t limit = std::min<uint64_t>(bytes, n.size - offset);
    unsigned page = within / kPage;
    for (;;) {
        const unsigned stop = n.units[index].RunEnd(page, !mapped.zero);
        const uint64_t contiguous = index * kUnit + stop * kPage - offset;
        if (contiguous >= limit || stop != 256 || index + 1 == n.units.size() ||
            (!mapped.zero && n.units[index + 1].physical != n.units[index].physical + 1)) {
            mapped.bytes = std::min<uint64_t>(limit, contiguous); break;
        }
        ++index; page = 0;
    }
    return mapped;
}

// Caller holds the shared/exclusive writer gate, but no map/catalog lock.
void EnsureUnits(Description& d, size_t count) {
    auto& v = *d.volume; auto& n = *d.node;
    bool reclaimed = false;
    for (;;) {
        std::unique_lock<std::shared_mutex> map_lock(n.data_mutex);
        if (n.units.size() >= count) return;
        std::unique_lock<std::mutex> lock(v.mutex);
        while (n.units.size() < count) {
            if (v.allocated == v.unit_count) {
                if (reclaimed) Fail(ENOSPC, "Axiom pool full (including reader pins)");
                lock.unlock(); map_lock.unlock();
                // Retirement might be waiting for its directory barrier while
                // every producer is waiting for space. Commit it here before
                // reporting exhaustion, without holding the allocation lock.
                v.Sync(); reclaimed = true; break;
            }
            const uint32_t u = v.Allocate();
            try { n.units.push_back(Allocation{u, {}}); }
            catch (...) { v.SetUsed(u, false); throw; }
            v.Dirty(n);
        }
    }
}

// Whole aligned writes take no bounce buffer. Partial-page WAL/metadata writes
// use at most 64 KiB; only already-valid edge pages require a read-modify-write.
size_t WriteData(Description& d, const char* data, size_t bytes, uint64_t offset,
                 uint64_t tail_generation = 0) {
    auto& v = *d.volume; auto& n = *d.node;
    size_t done = 0;
    try {
      while (done < bytes) {
        const uint64_t at = offset + done;
        const size_t index = at / kUnit;
        EnsureUnits(d, index + 1);
        Allocation allocation;
        {
            std::shared_lock<std::shared_mutex> map_lock(n.data_mutex);
            allocation = n.units[index];
        }
        const size_t within = at % kUnit;
        size_t count = std::min<uint64_t>(bytes - done, kUnit - within);
        const uint64_t physical = Physical(v, allocation.physical) + within;
        const bool aligned = !(physical % kPage) && !(count % kPage) &&
                             !(reinterpret_cast<uintptr_t>(data + done) % kPage);
        if (aligned) {
            if (tail_generation && d.tail) d.tail->generation = 0;
            ExactIO(v.fd.fd, const_cast<char*>(data + done), count, physical, true);
        } else {
            count = std::min<size_t>(count, 64 * 1024 - within % kPage);
            const size_t prefix = within % kPage;
            Aligned buffer(prefix + count); std::memset(buffer.data, 0, buffer.size);
            const unsigned first_page = within / kPage;
            auto read_edge = [&](char* target, size_t page_offset) {
                const uint64_t page = at - prefix + page_offset;
                if (tail_generation && d.tail &&
                    d.tail->generation == tail_generation && d.tail->page == page) {
                    std::memcpy(target, d.tail->bytes.data(), kPage);
                } else {
                    ExactIO(v.fd.fd, target, kPage, physical - prefix + page_offset, false);
                }
            };
            if (prefix && allocation.Valid(first_page))
                read_edge(buffer.data, 0);
            const size_t last_page = (prefix + count - 1) / kPage * kPage;
            if ((prefix + count) % kPage && allocation.Valid(first_page + last_page / kPage) && (!prefix || last_page != 0))
                read_edge(buffer.data + last_page, last_page);
            std::memcpy(buffer.data + prefix, data + done, count);
            ExactIO(v.fd.fd, buffer.data, buffer.size, physical - prefix, true);
            if (tail_generation) {
                if ((prefix + count) % kPage) {
                    if (!d.tail) d.tail = WriteTail::TryCreate(v);
                    if (d.tail) {
                        // Publish only a page whose complete physical write
                        // succeeded. Logical size/validity still use the exact
                        // caller byte count below, not the padded page length.
                        std::memcpy(d.tail->bytes.data(), buffer.data + last_page, kPage);
                        d.tail->page = at - prefix + last_page;
                        d.tail->generation = tail_generation;
                    }
                } else if (d.tail) d.tail->generation = 0;
            }
        }
        done += count;
        {
            std::unique_lock<std::shared_mutex> map_lock(n.data_mutex);
            std::lock_guard<std::mutex> lock(v.mutex);
            const bool changed = n.units[index].Set(within / kPage, Round(within + count) / kPage, true);
            if (changed || offset + done > n.size) {
                n.size = std::max<uint64_t>(n.size, offset + done);
                v.Dirty(n);
            }
        }
      }
    } catch (const std::system_error&) {
        if (tail_generation && d.tail) d.tail->generation = 0;
        // A later extent failure must not discard earlier completed bytes:
        // callers may retry the unwritten suffix (including O_APPEND writes).
        if (!done) throw;
    } catch (...) {
        if (tail_generation && d.tail) d.tail->generation = 0;
        throw;
    }
    return done;
}
void FillStat(const Inode& n, struct ::stat* st) {
    std::memset(st, 0, sizeof(*st));
    st->st_mode = (n.directory ? S_IFDIR : S_IFREG) | 0600;
    st->st_ino = n.id; st->st_nlink = !n.name.empty(); st->st_size = n.size;
    st->st_blksize = kPage; st->st_blocks = n.units.size() * (kUnit / 512);
}

}  // namespace

struct Mount::State { std::string root; std::shared_ptr<Volume> volume; };
size_t MaxTransferBytesForPath(const std::string& logical_path) {
    const auto enclosing = FindVolume(logical_path);
    return MaximumTransferBytes(enclosing ?
        "/proc/self/fd/" + std::to_string(enclosing->fd.fd) : logical_path);
}
Mount::Mount(const std::string& logical_root, const Options& options) {
    if (options.backend == Backend::Directory) {
        // Child databases in an enclosing pool still use its physical device.
        // Their logical names need not exist on the host filesystem at all.
        max_transfer_bytes_ = MaxTransferBytesForPath(logical_root);
        return;
    }
    max_transfer_bytes_ = MaximumTransferBytes(options.path);
    if (options.path.empty()) Fail(EINVAL, "pool backing path is empty");
    auto s = std::make_unique<State>(); s->root = Absolute(logical_root);
    if (s->root == "/") Fail(EINVAL, "pool logical root cannot be /");
    s->volume = std::make_shared<Volume>(options);
    s->volume->Load();
    {
        std::lock_guard<std::mutex> lock(mounts_mutex);
        for (const auto& m : mounts)
            if (Within(s->root, m.first) || Within(m.first, s->root)) Fail(EBUSY, "overlapping pool logical roots");
        mounts.emplace(s->root, s->volume);
    }
    state_ = std::move(s);
}
Mount::~Mount() {
    if (!state_) return;
    try { state_->volume->Sync(); }
    catch (const std::exception& e) {
        diagnostics_.Log(LogLevel::Error, "storage", [&](std::ostream& log) {
            log << "[storage] close sync failed: " << e.what() << '\n';
        });
    }
    std::lock_guard<std::mutex> lock(mounts_mutex);
    mounts.erase(state_->root);
}
PoolStats Mount::stats() const { return state_ ? state_->volume->Stats() : PoolStats{}; }
void Mount::sync() { if (state_) state_->volume->Sync(); }

void CreatePrewrittenFile(const std::string& path, uint64_t bytes) {
    if (bytes < kMinimumCapacity || bytes % kUnit || bytes > INT64_MAX)
        Fail(EINVAL, "prewritten capacity must be >=64 MiB and MiB-aligned");
    OwnedFd output;
    output.fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_DIRECT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (output.fd < 0) Fail(errno, "create prewritten pool " + path);
    if (::flock(output.fd, LOCK_EX | LOCK_NB) != 0) Fail(errno, "lock new pool");
    Aligned zero(4 * kUnit); std::memset(zero.data, 0, zero.size);
    for (uint64_t at = 0; at < bytes; at += zero.size)
        ExactIO(output.fd, zero.data, std::min<uint64_t>(zero.size, bytes - at), at, true);
    Durable(output.fd);
    // Keep exclusivity during formatting by transferring this already open fd.
    // A separate open would compete with our own flock.
    Options options{Backend::PrewrittenFile, path};
    const int owned = output.fd; output.fd = -1;
    auto v = std::make_shared<Volume>(options, owned); v->Format();
    const auto parent = std::filesystem::absolute(path).parent_path();
    OwnedFd dir; dir.fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir.fd < 0 || ::fsync(dir.fd) != 0) Fail(errno, "sync prewritten pool parent");
}
void FormatExisting(const Options& options, const std::string& confirm_destroy,
                    uint64_t raw_capacity_bytes) {
    if (options.backend == Backend::Directory) Fail(EINVAL, "format requires file or raw backend");
    const auto canonical = std::filesystem::canonical(options.path).string();
    if (confirm_destroy != canonical) Fail(EINVAL, "format requires exact canonical-path destruction confirmation");
    auto v = std::make_shared<Volume>(options);
    if (raw_capacity_bytes) {
        if (options.backend != Backend::RawDevice || raw_capacity_bytes < kMinimumCapacity ||
            raw_capacity_bytes % kUnit || raw_capacity_bytes > v->capacity)
            Fail(EINVAL, "raw pool capacity must be MiB-aligned, >=64 MiB and fit the device");
        v->capacity = raw_capacity_bytes;
    }
    if (v->capacity < kMinimumCapacity ||
        (options.backend == Backend::PrewrittenFile && v->capacity % kUnit))
        Fail(EINVAL, "format capacity must be >=64 MiB and MiB-aligned");
    // File mode promises written extents, not just fallocate reservations.
    // Explicit formatting materializes every byte; raw mode already has LBAs.
    if (options.backend == Backend::PrewrittenFile) {
        Aligned zero(4 * kUnit); std::memset(zero.data, 0, zero.size);
        for (uint64_t at = 0; at < v->capacity; at += zero.size)
            ExactIO(v->fd.fd, zero.data, std::min<uint64_t>(zero.size, v->capacity - at), at, true);
        Durable(v->fd.fd);
    }
    v->Format();
}
bool IsPoolFd(int fd) noexcept { return fd >= kVirtualBase; }
int open(const char* path, int flags, mode_t mode) {
    return Posix([&]() -> int {
        std::string name; auto v = FindVolume(path, &name);
        if (!v) return ::open(path, flags, mode);
        auto d = std::make_shared<Description>();
        d->volume = v; d->flags = flags;
        {
            std::lock_guard<std::mutex> lock(v->mutex);
            auto it = v->names.find(name);
            if (it == v->names.end()) {
                if (!(flags & O_CREAT)) { d->volume.reset(); Fail(ENOENT, "pool file " + name); }
                const auto parent = std::filesystem::path(name).parent_path().string();
                const auto parent_it = v->names.find(parent.empty() ? "." : parent);
                if (parent_it == v->names.end() || !parent_it->second->directory) {
                    d->volume.reset(); Fail(ENOENT, "pool parent " + parent);
                }
                auto n = std::make_shared<Inode>(); n->id = v->next_id++; n->name = name;
                v->nodes.emplace(n->id, n); v->names.emplace(name, n); v->Dirty(*n);
                d->node = n;
            } else {
                if ((flags & O_CREAT) && (flags & O_EXCL)) { d->volume.reset(); Fail(EEXIST, "pool file " + name); }
                d->node = it->second;
            }
            if ((flags & O_DIRECTORY) && !d->node->directory) { d->node.reset(); d->volume.reset(); Fail(ENOTDIR, "pool open directory"); }
            if (d->node->directory && (flags & O_ACCMODE) != O_RDONLY) { d->node.reset(); d->volume.reset(); Fail(EISDIR, "pool write directory"); }
            ++d->node->descriptions;
            d->counted = true;
        }
        const int result = Install(d);
        if ((flags & O_TRUNC) && !d->node->directory && storage::ftruncate(result, 0) != 0) {
            const int error = errno; storage::close(result); errno = error; return -1;
        }
        return result;
    });
}
int close(int fd) {
    if (!IsPoolFd(fd)) return ::close(fd);
    return Posix([&]() -> int {
        const uint32_t index = static_cast<uint32_t>(fd - kVirtualBase);
        Handle* h = HandleSlot(index).exchange(nullptr, std::memory_order_acq_rel);
        if (!h) Fail(EBADF, "pool close");
        delete h; return 0;
    });
}
int dup(int fd) {
    if (!IsPoolFd(fd)) return ::dup(fd);
    return Posix([&]() { return Install(Lookup(fd)->description); });
}
bool MapRead(int fd, off_t offset, size_t bytes, ReadExtent& result) {
    if (!IsPoolFd(fd)) { result = {fd, offset, bytes}; return true; }
    return Posix([&]() -> int {
        const auto& d = *Lookup(fd)->description;
        if ((d.flags & O_ACCMODE) == O_WRONLY) Fail(EBADF, "pool read write-only descriptor");
        std::shared_lock<std::shared_mutex> lock(d.node->data_mutex);
        result = MapLocked(d, offset, bytes); return 0;
    }) == 0;
}

ssize_t pread(int fd, void* buffer, size_t bytes, off_t offset) {
    if (!IsPoolFd(fd)) return ::pread(fd, buffer, bytes, offset);
    return Posix([&]() -> ssize_t {
        Bounds(offset, bytes);
        const auto& d = *Lookup(fd)->description;
        if ((d.flags & O_ACCMODE) == O_WRONLY) Fail(EBADF, "pool pread");
        if (d.node->directory) Fail(EISDIR, "pool pread directory");
        size_t done = 0;
        while (done < bytes) {
            ReadExtent mapped;
            {
                std::shared_lock<std::shared_mutex> lock(d.node->data_mutex);
                mapped = MapLocked(d, offset + done, bytes - done);
            }
            if (!mapped.bytes) break;
            char* out = static_cast<char*>(buffer) + done;
            if (mapped.zero) {
                std::memset(out, 0, mapped.bytes); done += mapped.bytes;
            } else if (!(mapped.offset % kPage) && !(mapped.bytes % kPage) && !(reinterpret_cast<uintptr_t>(out) % kPage)) {
                ExactIO(mapped.fd, out, mapped.bytes, mapped.offset, false);
                done += mapped.bytes;
            } else {
                const size_t prefix = mapped.offset % kPage;
                const size_t count = std::min<size_t>(mapped.bytes, 64 * 1024 - prefix);
                Aligned bounce(prefix + count);
                ExactIO(mapped.fd, bounce.data, bounce.size, mapped.offset - prefix, false);
                std::memcpy(out, bounce.data + prefix, count); done += count;
            }
        }
        return static_cast<ssize_t>(done);
    });
}
ssize_t pwrite(int fd, const void* buffer, size_t bytes, off_t offset) {
    if (!IsPoolFd(fd)) return ::pwrite(fd, buffer, bytes, offset);
    return Posix([&]() -> ssize_t {
        Bounds(offset, bytes);
        auto& d = *Lookup(fd)->description;
        if ((d.flags & O_ACCMODE) == O_RDONLY) Fail(EBADF, "pool pwrite");
        if (d.node->directory) Fail(EISDIR, "pool pwrite directory");
        size_t done = 0;
        if (!bytes) return 0;
        if (!(d.flags & O_APPEND) && !(offset % kPage) && !(bytes % kPage)) {
            std::shared_lock<std::shared_mutex> lock(d.node->write_mutex);
            d.node->write_generation.fetch_add(1, std::memory_order_relaxed);
            done = WriteData(d, static_cast<const char*>(buffer), bytes, offset);
        } else {
            std::unique_lock<std::shared_mutex> lock(d.node->write_mutex);
            const uint64_t previous = d.node->write_generation.fetch_add(1, std::memory_order_relaxed);
            const uint64_t generation = previous + 1;
            if (d.tail) d.tail->generation =
                d.tail->generation == previous ? generation : 0;
            if (d.flags & O_APPEND) {
                std::shared_lock<std::shared_mutex> map_lock(d.node->data_mutex);
                offset = d.node->size;
            }
            try {
                Bounds(offset, bytes);
                done = WriteData(d, static_cast<const char*>(buffer), bytes, offset, generation);
            } catch (...) {
                if (d.tail) d.tail->generation = 0;
                throw;
            }
        }
        if (d.flags & (O_SYNC | O_DSYNC)) {
            try { d.volume->Sync(); }
            catch (...) {
                // The write syscall can fail at its final durability barrier.
                // Invalidate by epoch; tail access itself still requires the
                // exclusive gate, which this post-I/O path does not hold.
                d.node->write_generation.fetch_add(1, std::memory_order_relaxed);
                throw;
            }
        }
        return static_cast<ssize_t>(done);
    });
}
ssize_t read(int fd, void* data, size_t bytes) {
    if (!IsPoolFd(fd)) return ::read(fd, data, bytes);
    return Posix([&]() -> ssize_t {
        auto& d = *Lookup(fd)->description;
        std::lock_guard<std::mutex> lock(d.offset_mutex);
        const auto n = storage::pread(fd, data, bytes, d.offset);
        if (n > 0) d.offset += n;
        return n;
    });
}
ssize_t write(int fd, const void* data, size_t bytes) {
    if (!IsPoolFd(fd)) return ::write(fd, data, bytes);
    return Posix([&]() -> ssize_t {
        auto& d = *Lookup(fd)->description;
        std::lock_guard<std::mutex> lock(d.offset_mutex);
        const auto n = storage::pwrite(fd, data, bytes, d.offset);
        if (n > 0) {
            if (d.flags & O_APPEND) {
                std::shared_lock<std::shared_mutex> file_lock(d.node->data_mutex);
                d.offset = d.node->size;
            } else d.offset += n;
        }
        return n;
    });
}
off_t lseek(int fd, off_t offset, int whence) {
    if (!IsPoolFd(fd)) return ::lseek(fd, offset, whence);
    return Posix([&]() -> off_t {
        auto& d = *Lookup(fd)->description;
        std::lock_guard<std::mutex> lock(d.offset_mutex);
        off_t base = 0;
        if (whence == SEEK_CUR) base = d.offset;
        else if (whence == SEEK_END) {
            std::shared_lock<std::shared_mutex> file_lock(d.node->data_mutex);
            base = d.node->size;
        } else if (whence != SEEK_SET) Fail(EINVAL, "pool lseek whence");
        if ((offset < 0 && offset < -base) || (offset > 0 && offset > INT64_MAX - base))
            Fail(EINVAL, "pool lseek offset");
        d.offset = base + offset; return d.offset;
    });
}
int fsync(int fd) {
    if (!IsPoolFd(fd)) return ::fsync(fd);
    return Posix([&]() { Lookup(fd)->description->volume->Sync(); return 0; });
}
int fsync_after_append(int fd, uint64_t end, int (*complete)(void*) noexcept,
                       void* context) {
    if (!complete) { errno = EINVAL; return -1; }
    struct Completion {
        int (*function)(void*) noexcept;
        void* context;
        bool called = false;
        int error = 0;
        int Wait() noexcept {
            if (!called) { called = true; error = function(context); }
            return error;
        }
        ~Completion() { Wait(); }
    } completion{complete, context};
    const int result = Posix([&]() -> int {
        if (!IsPoolFd(fd)) {
            if (const int error = completion.Wait()) Fail(error, "append completion");
            return ::fsync(fd);
        }
        if (!end || end > INT64_MAX || end % kPage) Fail(EINVAL, "pool append boundary");
        auto& d = *Lookup(fd)->description;
        if (d.node->directory || (d.flags & O_ACCMODE) == O_RDONLY)
            Fail(EBADF, "pool append descriptor");
        // Aligned writers share this gate; truncate/partial RMW cannot invalidate
        // the promised prefix. Reserve BEFORE commit_mutex: required data jobs
        // must not depend on a space-reclamation Sync behind our own commit.
        std::shared_lock<std::shared_mutex> writer(d.node->write_mutex);
        EnsureUnits(d, Round(end, kUnit) / kUnit);
        d.volume->Sync(false, d.node.get(), end, +[](void* p) noexcept {
            return static_cast<Completion*>(p)->Wait();
        }, &completion);
        return 0;
    });
    const int error = errno;
    completion.Wait(); // settle even when preparation failed before the callback
    errno = error;
    return result;
}
int fdatasync(int fd) {
    if (!IsPoolFd(fd)) return ::fdatasync(fd);
    return storage::fsync(fd);
}
int fstat(int fd, struct ::stat* result) {
    if (!IsPoolFd(fd)) return ::fstat(fd, result);
    return Posix([&]() {
        const auto& d = *Lookup(fd)->description;
        std::lock_guard<std::mutex> lock(d.volume->mutex);
        FillStat(*d.node, result); return 0;
    });
}
int stat(const char* path, struct ::stat* result) {
    return Posix([&]() {
        std::string name; auto v = FindVolume(path, &name);
        if (!v) return ::stat(path, result);
        std::lock_guard<std::mutex> lock(v->mutex);
        const auto it = v->names.find(name);
        if (it == v->names.end()) Fail(ENOENT, "pool stat " + name);
        FillStat(*it->second, result); return 0;
    });
}
int statvfs(const char* path, struct ::statvfs* result) {
    return Posix([&]() {
        auto v = FindVolume(path);
        if (!v) return ::statvfs(path, result);
        const auto s = v->Stats();
        std::memset(result, 0, sizeof(*result));
        result->f_bsize = kUnit; result->f_frsize = kUnit;
        result->f_blocks = s.usable_bytes / kUnit;
        result->f_bfree = result->f_bavail = (s.usable_bytes - s.allocated_bytes) / kUnit;
        result->f_namemax = 4096; return 0;
    });
}
int unlink(const char* path) {
    return Posix([&]() {
        std::string name; auto v = FindVolume(path, &name);
        if (!v) return ::unlink(path);
        std::lock_guard<std::mutex> lock(v->mutex);
        const auto it = v->names.find(name);
        if (it == v->names.end()) Fail(ENOENT, "pool unlink " + name);
        if (it->second->directory) Fail(EISDIR, "pool unlink directory");
        auto n = it->second; n->name.clear(); v->Dirty(*n); v->retired.insert(n->id);
        v->names.erase(it); return 0;
    });
}
int rename(const char* from, const char* to) {
    return Posix([&]() {
        std::string a, b; auto v = FindVolume(from, &a), other = FindVolume(to, &b);
        if (!v && !other) return ::rename(from, to);
        if (v != other) Fail(EXDEV, "rename across storage backends");
        std::lock_guard<std::mutex> lock(v->mutex);
        auto src = v->names.find(a);
        if (src == v->names.end()) Fail(ENOENT, "pool rename source");
        if (src->second->directory) Fail(EINVAL, "pool directory rename unsupported");
        if (a == b) return 0;
        auto parent = std::filesystem::path(b).parent_path().string();
        auto par = v->names.find(parent.empty() ? "." : parent);
        if (par == v->names.end() || !par->second->directory) Fail(ENOENT, "pool rename parent");
        auto dest = v->names.find(b);
        if (dest != v->names.end()) {
            if (dest->second->directory) Fail(EISDIR, "pool rename destination");
            auto old = dest->second;
            old->name.clear(); v->Dirty(*old); v->retired.insert(old->id);
            v->names.erase(dest);
        }
        auto n = src->second;
        v->names.emplace(b, n); v->names.erase(src); n->name = b; v->Dirty(*n);
        return 0;
    });
}
int link(const char* from, const char* to) {
    return Posix([&]() {
        std::string source, destination;
        if (FindVolume(from, &source) || FindVolume(to, &destination))
            Fail(EXDEV, "hard link involving a pool backend");
        return ::link(from, to);
    });
}
int ftruncate(int fd, off_t size) {
    if (!IsPoolFd(fd)) return ::ftruncate(fd, size);
    return Posix([&]() {
        Bounds(size, 0); auto& d = *Lookup(fd)->description;
        if ((d.flags & O_ACCMODE) == O_RDONLY) Fail(EBADF, "pool truncate");
        if (d.node->directory) Fail(EISDIR, "pool truncate directory");
        std::unique_lock<std::shared_mutex> file_lock(d.node->write_mutex);
        auto& n = *d.node; auto& v = *d.volume;
        n.write_generation.fetch_add(1, std::memory_order_relaxed);
        if (d.tail) d.tail->generation = 0;
        // The exclusive gate keeps size stable against writers/truncate.
        if (uint64_t(size) >= n.size) {
            EnsureUnits(d, Round(size, kUnit) / kUnit);
            std::unique_lock<std::shared_mutex> map_lock(n.data_mutex);
            std::lock_guard<std::mutex> lock(v.mutex);
            if (n.size != uint64_t(size)) { n.size = size; v.Dirty(n); }
            return 0;
        }
        // Preserve a partial last page, but clear its truncated suffix before
        // it can be exposed by later growth. No full-extent zero-writing.
        if (size % kPage && n.units[size / kUnit].Valid((size % kUnit) / kPage)) {
            const auto physical = Physical(v, n.units[size / kUnit].physical) +
                                  (size % kUnit) - (size % kPage);
            Aligned page(kPage); ExactIO(v.fd.fd, page.data, kPage, physical, false);
            std::memset(page.data + size % kPage, 0, kPage - size % kPage);
            ExactIO(v.fd.fd, page.data, kPage, physical, true);
        }
        std::unique_lock<std::shared_mutex> map_lock(n.data_mutex);
        std::lock_guard<std::mutex> lock(v.mutex);
        const size_t keep = Round(size, kUnit) / kUnit;
        if (keep < n.units.size()) {
            auto retired = std::make_shared<Inode>(); retired->id = v.next_id++;
            retired->pin_owner = d.node;
            retired->units.assign(n.units.begin() + keep, n.units.end());
            v.nodes.emplace(retired->id, retired); v.retired.insert(retired->id); v.Dirty(*retired);
            n.units.resize(keep);
        }
        if (keep) n.units.back().Set(Round(uint64_t(size) - (keep - 1) * kUnit) / kPage, 256, false);
        n.size = size; v.Dirty(n); return 0;
    });
}
int sync_file_range(int fd, off_t offset, off_t bytes, unsigned flags) {
    if (!IsPoolFd(fd)) return ::sync_file_range(fd, offset, bytes, flags);
    // Pool writes are already direct. This is a writeback hint, not a barrier.
    return Posix([&]() { (void)Lookup(fd); return 0; });
}
int posix_fadvise(int fd, off_t offset, off_t bytes, int advice) {
    if (!IsPoolFd(fd)) return ::posix_fadvise(fd, offset, bytes, advice);
    return Posix([&]() { (void)Lookup(fd); return 0; });
}

namespace fs {
namespace {
void Throw(const std::error_code& ec, const char* operation, const path& p) {
    if (ec) throw filesystem_error(operation, p, ec);
}
bool Status(const path& p, struct ::stat& st, std::error_code& ec) {
    if (storage::stat(p.c_str(), &st) == 0) { ec.clear(); return true; }
    if (errno == ENOENT || errno == ENOTDIR) ec.clear();
    else ec.assign(errno, std::system_category());
    return false;
}
}
bool exists(const path& p, std::error_code& ec) {
    if (!FindVolume(p)) return std::filesystem::exists(p, ec);
    struct ::stat st{}; return Status(p, st, ec);
}
bool exists(const path& p) { std::error_code ec; const bool b = fs::exists(p, ec); Throw(ec, "exists", p); return b; }
bool is_regular_file(const path& p, std::error_code& ec) {
    if (!FindVolume(p)) return std::filesystem::is_regular_file(p, ec);
    struct ::stat st{}; return Status(p, st, ec) && S_ISREG(st.st_mode);
}
bool is_regular_file(const path& p) { std::error_code ec; const bool b = fs::is_regular_file(p, ec); Throw(ec, "is_regular_file", p); return b; }
bool is_directory(const path& p, std::error_code& ec) {
    if (!FindVolume(p)) return std::filesystem::is_directory(p, ec);
    struct ::stat st{}; return Status(p, st, ec) && S_ISDIR(st.st_mode);
}
bool is_directory(const path& p) { std::error_code ec; const bool b = fs::is_directory(p, ec); Throw(ec, "is_directory", p); return b; }
bool create_directory(const path& p, std::error_code& ec) {
    ec.clear();
    std::string name; auto v = FindVolume(p, &name);
    if (!v) return std::filesystem::create_directory(p, ec);
    try {
        std::lock_guard<std::mutex> lock(v->mutex);
        const auto found = v->names.find(name);
        if (found != v->names.end()) {
            if (!found->second->directory) Fail(EEXIST, "pool create_directory");
            return false;
        }
        const auto parent = path(name).parent_path().string();
        const auto owner = v->names.find(parent.empty() ? "." : parent);
        if (owner == v->names.end()) Fail(ENOENT, "pool create_directory parent");
        if (!owner->second->directory) Fail(ENOTDIR, "pool create_directory parent");
        auto n = std::make_shared<Inode>(); n->id = v->next_id++; n->name = name; n->directory = true;
        // Publish the namespace entry under the same lock as its parent check.
        // A failed allocation must leave no partial directory/catalog entry.
        try {
            v->nodes.emplace(n->id, n); v->names.emplace(name, n); v->Dirty(*n);
        } catch (...) {
            v->dirty.erase(n->id); v->names.erase(name); v->nodes.erase(n->id); throw;
        }
        return true;
    } catch (const std::system_error& e) { ec = e.code(); return false; }
}
bool create_directory(const path& p) { std::error_code ec; const bool b = fs::create_directory(p, ec); Throw(ec, "create_directory", p); return b; }
bool create_directories(const path& p, std::error_code& ec) {
    ec.clear();
    std::string name; auto v = FindVolume(p, &name);
    if (!v) return std::filesystem::create_directories(p, ec);
    try {
        std::lock_guard<std::mutex> lock(v->mutex);
        if (name == ".") return false;
        std::string current;
        bool made = false;
        for (const auto& component : path(name)) {
            if (!current.empty()) current += '/';
            current += component.string();
            const auto it = v->names.find(current);
            if (it != v->names.end()) {
                if (!it->second->directory) Fail(ENOTDIR, "pool create_directories");
            } else {
                auto n = std::make_shared<Inode>(); n->id = v->next_id++; n->name = current; n->directory = true;
                v->nodes.emplace(n->id, n); v->names.emplace(current, n); v->Dirty(*n); made = true;
            }
        }
        return made;
    } catch (const std::system_error& e) { ec = e.code(); return false; }
}
bool create_directories(const path& p) { std::error_code ec; const bool b = fs::create_directories(p, ec); Throw(ec, "create_directories", p); return b; }
bool remove(const path& p, std::error_code& ec) {
    ec.clear();
    std::string name; auto v = FindVolume(p, &name);
    if (!v) return std::filesystem::remove(p, ec);
    {
        std::lock_guard<std::mutex> lock(v->mutex);
        const auto it = v->names.find(name);
        if (it == v->names.end()) return false;
        if (it->second->directory) {
            const auto next = v->names.lower_bound(name + '/');
            if (name == "." || (next != v->names.end() && Within(next->first, name))) {
                ec.assign(ENOTEMPTY, std::system_category()); return false;
            }
            auto n = it->second; n->name.clear(); v->Dirty(*n); v->retired.insert(n->id);
            v->names.erase(it); return true;
        }
    }
    if (storage::unlink(p.c_str()) == 0) return true;
    if (errno != ENOENT) ec.assign(errno, std::system_category());
    return false;
}
bool remove(const path& p) { std::error_code ec; const bool b = fs::remove(p, ec); Throw(ec, "remove", p); return b; }
void rename(const path& a, const path& b, std::error_code& ec) {
    ec.clear(); if (storage::rename(a.c_str(), b.c_str()) != 0) ec.assign(errno, std::system_category());
}
void rename(const path& a, const path& b) { std::error_code ec; fs::rename(a, b, ec); Throw(ec, "rename", a); }
uintmax_t file_size(const path& p, std::error_code& ec) {
    if (!FindVolume(p)) return std::filesystem::file_size(p, ec);
    struct ::stat st{};
    ec.clear();
    if (storage::stat(p.c_str(), &st) != 0) ec.assign(errno, std::system_category());
    else if (S_ISDIR(st.st_mode)) ec.assign(EISDIR, std::system_category());
    return ec ? uintmax_t(-1) : uintmax_t(st.st_size);
}
uintmax_t file_size(const path& p) { std::error_code ec; const auto n = fs::file_size(p, ec); Throw(ec, "file_size", p); return n; }
space_info space(const path& p, std::error_code& ec) {
    auto v = FindVolume(p);
    if (!v) return std::filesystem::space(p, ec);
    ec.clear(); const auto s = v->Stats();
    return {s.usable_bytes, s.usable_bytes - s.allocated_bytes, s.usable_bytes - s.allocated_bytes};
}
space_info space(const path& p) { std::error_code ec; const auto s = fs::space(p, ec); Throw(ec, "space", p); return s; }
directory_iterator::directory_iterator(const path& p) {
    std::error_code ec;
    *this = directory_iterator(p, ec); Throw(ec, "directory_iterator", p);
}
directory_iterator::directory_iterator(const path& p, std::error_code& ec)
    : directory_iterator(p, std::string{}, ec) {}
directory_iterator::directory_iterator(const path& p,
                                       const std::string& filename_prefix,
                                       std::error_code& ec) {
    ec.clear();
    if (filename_prefix.find('/') != std::string::npos ||
        filename_prefix.find('\0') != std::string::npos) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return;
    }
    std::string name; auto v = FindVolume(p, &name);
    if (!v) {
        for (const auto& entry : std::filesystem::directory_iterator(p, ec)) {
            if (filename_prefix.empty() ||
                entry.path().filename().string().rfind(filename_prefix, 0) == 0)
                entries_.emplace_back(entry);
        }
        return;
    }
    std::lock_guard<std::mutex> lock(v->mutex);
    auto dir = v->names.find(name);
    if (dir == v->names.end() || !dir->second->directory) { ec.assign(ENOENT, std::system_category()); return; }
    const std::string directory_prefix = name == "." ? "" : name + '/';
    const std::string prefix = directory_prefix + filename_prefix;
    for (auto it = v->names.lower_bound(prefix); it != v->names.end(); ++it) {
        if (it->first.compare(0, prefix.size(), prefix) != 0) break;
        const auto tail = it->first.substr(directory_prefix.size());
        if (tail.empty() || tail == "." || tail.find('/') != std::string::npos) continue;
        entries_.emplace_back(p / tail);
    }
}
}  // namespace fs

FileBuffer::~FileBuffer() { close(); }
bool FileBuffer::open(const fs::path& p, std::ios::openmode mode) {
    if (is_open()) return false;
    int flags = (mode & std::ios::out) ? ((mode & std::ios::in) ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (mode & std::ios::out) flags |= O_CREAT;
    if ((mode & std::ios::trunc) || ((mode & std::ios::out) && !(mode & (std::ios::app | std::ios::in)))) flags |= O_TRUNC;
    if (mode & std::ios::app) flags |= O_APPEND;
    fd_ = storage::open(p.c_str(), flags | O_CLOEXEC, 0644);
    if (fd_ < 0) return false;
    setg(input_, input_, input_);
    if (mode & std::ios::out) setp(output_, output_ + sizeof(output_));
    else setp(nullptr, nullptr);
    if ((mode & std::ios::ate) && storage::lseek(fd_, 0, SEEK_END) < 0) { close(); return false; }
    return true;
}
bool FileBuffer::close() {
    if (fd_ < 0) return true;
    const bool flushed = sync() == 0;
    const int rc = storage::close(fd_); fd_ = -1;
    setg(nullptr, nullptr, nullptr); setp(nullptr, nullptr);
    return flushed && rc == 0;
}
FileBuffer::int_type FileBuffer::underflow() {
    if (gptr() && gptr() < egptr()) return traits_type::to_int_type(*gptr());
    ssize_t n;
    do { n = storage::read(fd_, input_, sizeof(input_)); } while (n < 0 && errno == EINTR);
    if (n <= 0) return traits_type::eof();
    setg(input_, input_, input_ + n);
    return traits_type::to_int_type(*gptr());
}
int FileBuffer::sync() {
    if (!pbase()) return 0;
    const size_t count = pptr() - pbase();
    size_t done = 0;
    while (done < count) {
        const ssize_t n = storage::write(fd_, pbase() + done, count - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            std::memmove(output_, output_ + done, count - done);
            setp(output_, output_ + sizeof(output_)); pbump(static_cast<int>(count - done));
            return -1;
        }
        done += n;
    }
    setp(output_, output_ + sizeof(output_)); return 0;
}
FileBuffer::int_type FileBuffer::overflow(int_type ch) {
    if (!pbase() || sync() != 0) return traits_type::eof();
    if (!traits_type::eq_int_type(ch, traits_type::eof())) { *pptr() = traits_type::to_char_type(ch); pbump(1); }
    return traits_type::not_eof(ch);
}
std::streamsize FileBuffer::xsputn(const char* p, std::streamsize n) { return std::streambuf::xsputn(p, n); }
FileBuffer::pos_type FileBuffer::seekoff(off_type off, std::ios::seekdir dir, std::ios::openmode) {
    if (sync() != 0 || fd_ < 0) return pos_type(off_type(-1));
    int whence = SEEK_SET;
    if (dir == std::ios::cur) { whence = SEEK_CUR; if (gptr()) off -= egptr() - gptr(); }
    else if (dir == std::ios::end) whence = SEEK_END;
    else if (dir != std::ios::beg) return pos_type(off_type(-1));
    const off_t result = storage::lseek(fd_, off, whence);
    if (result < 0) return pos_type(off_type(-1));
    setg(input_, input_, input_); return pos_type(result);
}
FileBuffer::pos_type FileBuffer::seekpos(pos_type p, std::ios::openmode m) { return seekoff(off_type(p), std::ios::beg, m); }

}  // namespace axiom::storage
