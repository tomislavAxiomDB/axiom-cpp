#include "options_file.h"
#include "column_family_registry.h"
#include "storage_io.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <tuple>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace {
using Json = nlohmann::json;
using Files = std::map<std::string, std::string>;
void Check(bool ok) { if (!ok) std::abort(); }
Files files, golden;
std::string opened;
bool active = false, allow_write = false, short_reads = false;
size_t position = 0, calls = 0;
constexpr int kFd = 77;
struct Clock final : axiom::Clock { uint64_t NowMicros() const noexcept override { return 1234; } };
axiom::Options Sentinel() {
    axiom::Options options;
    options.abort_on_invariant_violation = true;
    options.clock = std::make_shared<Clock>();
    options.ttl_seconds = {{"sentinel", 99}};
    return options;
}
auto Fields(const axiom::Options& o) {
    return std::tie(o.logger, o.abort_on_invariant_violation, o.merge_operators, o.compaction_filters,
        o.ttl_seconds, o.clock, o.create_if_missing, o.error_if_exists, o.disable_wal,
        o.memory_budget_bytes, o.memtable_shards, o.adaptive_memtable_shards, o.memtable_bytes,
        o.flush_threads, o.compaction_threads, o.merge_partitions, o.k_l0, o.k_general,
        o.l0_generations, o.routing_bits, o.routing_lookahead_bits, o.routing_fill_target, o.align_small_records);
}
std::string Digest(const std::string& bytes) {
    char hex[17]; std::snprintf(hex, sizeof(hex), "%016llx",
        static_cast<unsigned long long>(XXH3_64bits(bytes.data(), bytes.size())));
    return hex;
}
}

// Test-only logical files. No production files or database are opened.
namespace axiom::storage {
int open(const char* path, int flags, mode_t) {
    Check(!active); const std::string name(path);
    if (flags & O_DIRECTORY) Check(allow_write && name == "/fixture");
    else if ((flags & O_ACCMODE) == O_WRONLY) {
        Check(allow_write && (flags & O_CREAT));
        if (flags & O_TRUNC) files[name].clear();
    } else {
        Check((flags & O_ACCMODE) == O_RDONLY);
        if (!files.count(name)) { errno = ENOENT; return -1; }
    }
    opened = name; active = true; position = calls = 0; return kFd;
}
int close(int fd) { Check(active && fd == kFd); active = false; return 0; }
int fstat(int fd, struct stat* out) {
    Check(active && fd == kFd && files.count(opened));
    *out = {}; out->st_mode = S_IFREG | 0600; out->st_size = files.at(opened).size(); return 0;
}
ssize_t read(int fd, void* out, size_t bytes) {
    Check(active && fd == kFd && files.count(opened)); const auto& input = files.at(opened);
    Check(position <= input.size());
    if (short_reads && ++calls % 7 == 0) { errno = EINTR; return -1; }
    const size_t count = std::min({bytes, input.size() - position, short_reads ? size_t{17} : bytes});
    if (count) std::memcpy(out, input.data() + position, count);
    position += count; return count;
}
ssize_t write(int fd, const void* data, size_t bytes) {
    Check(active && allow_write && fd == kFd && files.count(opened));
    files[opened].append(static_cast<const char*>(data), bytes); return bytes;
}
int fsync(int fd) { Check(active && allow_write && fd == kFd); return 0; }
int rename(const char* from, const char* to) {
    Check(!active && allow_write && files.count(from)); files[to] = std::move(files.at(from)); files.erase(from); return 0;
}
namespace fs {
bool is_directory(const path& name, std::error_code& error) { error.clear(); return name == "/fixture"; }
directory_iterator::directory_iterator(const path& root) {
    for (const auto& file : files) if (path(file.first).parent_path() == root) entries_.emplace_back(path(file.first));
}
directory_iterator::directory_iterator(const path& root, std::error_code& error) : directory_iterator(root) { error.clear(); }
}
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Check(!active);
    if (golden.empty()) {
        allow_write = true;
        axiom::ColumnFamilyRegistry registry("/fixture"); Check(registry.Open(true, false, 7).ok());
        axiom::Options options; options.ttl_seconds = {{"default", 7}};
        Check(axiom::PersistOptions("/fixture", options).ok());
        golden = files; allow_write = false;
        auto loaded = options; Check(axiom::LoadOptions("/fixture", &loaded).ok() && Fields(loaded) == Fields(options));
    }
    files = golden;
    const auto mode = size ? data[0] % 3 : 0;
    const std::string bytes(reinterpret_cast<const char*>(data + (size != 0)), size - (size != 0));
    if (mode == 2) files["/fixture/CURRENT_OPTIONS"] = bytes;
    else if (mode == 1) {
        // Repair the envelope around mutated JSON payloads to reach field
        // validation. Arbitrary envelope bytes are covered independently.
        const auto payload = Json::parse(bytes, nullptr, false);
        if (payload.is_discarded()) return 0;
        files["/fixture/OPTIONS-1"] = Json{{"options", payload}, {"checksum", Digest(payload.dump())}}.dump();
    } else files["/fixture/OPTIONS-1"] = bytes;
    const auto original = files;
    const auto sentinel = Sentinel(); auto reference = sentinel;
    auto reference_code = axiom::Status::Code::kOk;
    for (bool short_io : {false, true}) {
        short_reads = short_io; auto options = sentinel;
        const auto status = axiom::LoadOptions("/fixture", &options);
        Check(!active && files == original && (status.ok() || status.IsCorruption() || status.IsNotSupported()));
        if (!status.ok()) Check(Fields(options) == Fields(sentinel));
        else {
            Check(options.clock == sentinel.clock && options.abort_on_invariant_violation &&
                  options.ttl_seconds == std::map<std::string, uint64_t>{{"default", 7}});
        }
        if (!short_io) { reference = options; reference_code = status.code(); }
        else Check(reference_code == status.code() && Fields(reference) == Fields(options));
    }
    if (reference_code == axiom::Status::Code::kOk) {
        allow_write = true; Check(axiom::PersistOptions("/fixture", reference).ok()); allow_write = false;
        auto reopened = sentinel;
        Check(axiom::LoadOptions("/fixture", &reopened).ok() && Fields(reference) == Fields(reopened));
    }
    Check(!active);
    return 0;
}
