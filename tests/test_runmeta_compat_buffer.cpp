#include "run_metadata_io.h"
#include "fence_restart.h"
#include "storage_io.h"

#include <array>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

namespace io = axiom::storage;
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::string("check failed: ") + #x + " line " + std::to_string(__LINE__)); } while (0)

namespace {
constexpr size_t kBufferBytes = 64 * 1024;
const std::array<std::string, 3> suffixes{{".bmeta", ".vpmeta", ".csmeta"}};
enum class Fault { None, PartialEintr, TailWrite, Sync };
struct Observation {
    size_t writes = 0, bytes = 0, syncs = 0;
    bool closed = false, renamed = false;
};
std::array<Observation, 3> observed{};
std::array<size_t, 3> expected_sizes{};
std::string watched_base;
bool capture = false, ordering_ok = true;
Fault fault = Fault::None;

int IdentifyPath(const std::string& path) {
    if (!capture) return -1;
    for (size_t i = 0; i < suffixes.size(); ++i)
        if (path == watched_base + suffixes[i] + ".tmp") return static_cast<int>(i);
    return -1;
}
int IdentifyFd(int fd) {
    if (!capture) return -1;
    std::array<char, 4096> path{};
    const auto link = "/proc/self/fd/" + std::to_string(fd);
    const ssize_t size = ::readlink(link.c_str(), path.data(), path.size());
    return size >= 0 ? IdentifyPath(std::string(path.data(), static_cast<size_t>(size))) : -1;
}
}

extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" int __real_fsync(int);
extern "C" int __real_close(int);
extern "C" int __real_rename(const char*, const char*);
extern "C" ssize_t __wrap_write(int fd, const void* bytes, size_t size) {
    const int file = IdentifyFd(fd);
    if (file < 0) return __real_write(fd, bytes, size);
    auto& seen = observed[file];
    ordering_ok &= !seen.closed && seen.syncs == 0 && size <= kBufferBytes &&
                   reinterpret_cast<uintptr_t>(bytes) % 4096 == 0;
    const size_t attempt = seen.writes++;
    if (file == 0 && fault == Fault::PartialEintr && attempt == 0) {
        errno = EINTR; return -1;
    }
    if (file == 0 && fault == Fault::TailWrite && size < kBufferBytes) {
        errno = EIO; return -1;
    }
    const size_t amount = file == 0 && fault == Fault::PartialEintr && attempt == 1
        ? size / 2 : size;
    const ssize_t written = __real_write(fd, bytes, amount);
    if (written > 0) seen.bytes += static_cast<size_t>(written);
    return written;
}
extern "C" int __wrap_fsync(int fd) {
    const int file = IdentifyFd(fd);
    if (file >= 0) {
        auto& seen = observed[file];
        ordering_ok &= !seen.closed && seen.bytes == expected_sizes[file];
        ++seen.syncs;
        if (file == 0 && fault == Fault::Sync) { errno = EIO; return -1; }
    }
    return __real_fsync(fd);
}
extern "C" int __wrap_close(int fd) {
    const int file = IdentifyFd(fd);
    if (file >= 0) observed[file].closed = true;
    return __real_close(fd);
}
extern "C" int __wrap_rename(const char* from, const char* to) {
    const int file = IdentifyPath(from);
    if (file >= 0) {
        auto& seen = observed[file];
        ordering_ok &= seen.closed && seen.syncs == 1 &&
                       seen.bytes == expected_sizes[file] &&
                       to == watched_base + suffixes[file];
        seen.renamed = true;
    }
    return __real_rename(from, to);
}

namespace {
template<class T> void Scalar(std::vector<uint8_t>& bytes, T value) {
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    bytes.insert(bytes.end(), p, p + sizeof(value));
}
void Varint(std::vector<uint8_t>& bytes, uint32_t value) {
    std::array<uint8_t, 5> groups{};
    size_t count = 0;
    do {
        groups[count++] = value & 0x7f;
        value >>= 7;
    } while (value);
    // The compatibility format uses MSB-first base-128, not LEB128.
    while (count) {
        --count;
        bytes.push_back(groups[count] | (count ? 0x80 : 0));
    }
}
std::array<std::vector<uint8_t>, 3> Reference(const axiom::BucketMetadata& metadata) {
    std::array<std::vector<uint8_t>, 3> result;
    for (const auto& chunk : metadata.chunks) {
        Scalar(result[0], chunk.start_page_index);
        Scalar(result[0], chunk.end_page_index);
        Scalar(result[0], chunk.num_separators);
        Varint(result[0], static_cast<uint32_t>(chunk.compressed_data.size()));
        result[0].insert(result[0].end(), chunk.compressed_data.begin(), chunk.compressed_data.end());
    }
    result[1].assign(metadata.valid_pages_bitmap.begin(), metadata.valid_pages_bitmap.end());
    for (const auto& separator : metadata.chunk_separators) {
        Varint(result[2], static_cast<uint32_t>(separator.size()));
        result[2].insert(result[2].end(), separator.begin(), separator.end());
    }
    return result;
}
std::vector<uint8_t> Read(const std::string& path) {
    const auto size = io::fs::file_size(path);
    std::vector<uint8_t> bytes(size);
    io::ifstream input(path, std::ios::binary);
    CHECK(input.good());
    if (size) input.read(reinterpret_cast<char*>(bytes.data()), size);
    CHECK(input.good());
    return bytes;
}
axiom::BucketMetadata Metadata() {
    axiom::BucketMetadata metadata;
    metadata.bucket_id = "bucket-23";
    metadata.bucket_number = 23;
    metadata.prefix_length = 2;
    metadata.sstable_ids = {0};
    metadata.published_key_ranges = {{{0}, {255}}};
    metadata.valid_pages_bitmap.resize(1025, 0xff);
    std::vector<uint8_t> fence;
    CHECK(axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &fence));
    for (uint64_t i = 0; i < 8193; ++i) {
        axiom::ChunkEntry chunk;
        chunk.start_page_index = i;
        chunk.end_page_index = i + 1;
        chunk.readable_end_page_index = i + 1;
        chunk.compressed_data = fence;
        metadata.chunks.push_back(std::move(chunk));
        if (i) {
            // Include multi-byte lengths as well as the ordinary eight-byte
            // keys, and cross both full-buffer and final-partial boundaries.
            std::vector<uint8_t> separator(i % 1024 == 0 ? 257 : 8);
            for (unsigned b = 0; b < 8; ++b) separator[7 - b] = i >> (8 * b);
            metadata.chunk_separators.push_back(std::move(separator));
        }
    }
    return metadata;
}
void CheckFiles(const std::string& base, const std::array<std::vector<uint8_t>, 3>& expected) {
    for (size_t i = 0; i < expected.size(); ++i) {
        CHECK(Read(base + suffixes[i]) == expected[i]);
        CHECK(!io::fs::exists(base + suffixes[i] + ".tmp"));
    }
}
bool Publish(const std::string& root, const axiom::BucketMetadata& metadata,
             Fault selected, std::error_code& error, bool watch) {
    observed = {};
    ordering_ok = true;
    fault = selected;
    watched_base = root + "/" + metadata.bucket_id;
    capture = watch;
    const bool okay = axiom::WriteRunMetaFilesAtomic(root, metadata.bucket_id, metadata, error);
    capture = false;
    return okay;
}
void Exercise(const std::string& root, bool watch) {
    CHECK(io::fs::create_directories(root));
    { io::ofstream sst(root + "/bucket-23-0000.sst", std::ios::binary); sst.put('\0'); CHECK(sst.good()); }
    auto metadata = Metadata();
    const auto expected = Reference(metadata);
    for (size_t i = 0; i < expected.size(); ++i) expected_sizes[i] = expected[i].size();
    CHECK(expected[0].size() > kBufferBytes && expected[2].size() > kBufferBytes);
    CHECK(expected[0].size() % kBufferBytes != 0 && expected[2].size() % kBufferBytes != 0);
    const std::string base = root + "/" + metadata.bucket_id;
    std::error_code error;
    CHECK(Publish(root, metadata, Fault::None, error, watch)); CHECK(!error);
    CheckFiles(base, expected);
    if (watch) {
        CHECK(ordering_ok);
        for (size_t i = 0; i < observed.size(); ++i) {
            const auto& seen = observed[i];
            CHECK(seen.writes == (expected[i].size() + kBufferBytes - 1) / kBufferBytes);
            CHECK(seen.bytes == expected[i].size() && seen.syncs == 1 && seen.closed && seen.renamed);
        }
    }
    axiom::BucketMetadata loaded;
    CHECK(!loaded.load_from_disk(root, metadata.bucket_id));
    CHECK(loaded.chunks.size() == metadata.chunks.size());
    CHECK(loaded.chunk_separators == metadata.chunk_separators);
    CHECK(loaded.valid_pages_bitmap == metadata.valid_pages_bitmap);
    if (!watch) return;

    const auto committed_runmeta = Read(base + ".rmeta");
    auto changed = metadata;
    changed.chunks.front().num_separators += 1; // same encoded size, different bytes
    for (Fault failure : {Fault::TailWrite, Fault::Sync}) {
        error.clear();
        CHECK(!Publish(root, changed, failure, error, true));
        CHECK(error == std::errc::io_error);
        CHECK(!observed[0].renamed);
        CheckFiles(base, expected);
        CHECK(Read(base + ".rmeta") == committed_runmeta);
    }
    error.clear();
    CHECK(Publish(root, metadata, Fault::PartialEintr, error, true)); CHECK(!error);
    CHECK(ordering_ok);
    CHECK(observed[0].writes == (expected[0].size() + kBufferBytes - 1) / kBufferBytes + 2);
    CheckFiles(base, expected);
    CHECK(Read(base + ".rmeta") == committed_runmeta);
}
}

int main() {
    try {
        char pattern[] = "/tmp/axiom-runmeta-compat.XXXXXX";
        const char* made = ::mkdtemp(pattern); CHECK(made);
        const std::string temp = made;
        struct Cleanup {
            std::string path;
            ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
        } cleanup{temp};
        Exercise(temp + "/directory", true);
        std::cout << "PASS compatibility metadata bytes, aligned coalescing, durability order and write/sync failures\n";
        io::CreatePrewrittenFile(temp + "/pool", 128ull << 20);
        {
            io::Mount mount(temp + "/logical", {io::Backend::PrewrittenFile, temp + "/pool"});
            Exercise(temp + "/logical/subdir", false);
        }
        {
            io::Mount mount(temp + "/logical", {io::Backend::PrewrittenFile, temp + "/pool"});
            const auto metadata = Metadata();
            CheckFiles(temp + "/logical/subdir/bucket-23", Reference(metadata));
            axiom::BucketMetadata loaded;
            CHECK(!loaded.load_from_disk(temp + "/logical/subdir", metadata.bucket_id));
            CHECK(loaded.chunk_separators == metadata.chunk_separators);
        }
        CHECK(!fs::exists(temp + "/logical"));
        std::cout << "PASS compatibility metadata on direct pool and durable reopen\n";
    } catch (const std::exception& e) {
        capture = false;
        std::cerr << e.what() << '\n';
        return 1;
    }
}
