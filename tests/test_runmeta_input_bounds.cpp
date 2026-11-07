#include "bucket_metadata.h"
#include "record_page.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <unistd.h>

namespace {
thread_local size_t allocation_limit = 0, refused_bytes = 0;
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Store64(uint8_t* out, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) out[i] = uint8_t(value >> (8 * i));
}
void Rehash(std::vector<uint8_t>& bytes) {
    uint64_t hash = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < bytes.size() - 8; ++i) { hash ^= bytes[i]; hash *= UINT64_C(1099511628211); }
    Store64(bytes.data() + bytes.size() - 8, hash);
}
}
extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t bytes) {
    if (allocation_limit && bytes > allocation_limit) { refused_bytes = bytes; throw std::bad_alloc(); }
    return __real__Znwm(bytes);
}

int main() {
    char name[] = "/tmp/axiom-runmeta-input-XXXXXX";
    if (!mkdtemp(name)) return 1;
    const std::filesystem::path root(name), path = root / "bucket-7.rmeta";
    try {
        axiom::RangeTombstoneIndex ranges;
        Require(axiom::RangeTombstoneIndex::Build({{"a", "z", 10}}, axiom::kRecordPageBytes, &ranges).ok(), "range fixture");
        axiom::BucketMetadata golden;
        golden.bucket_id = "bucket-7"; golden.bucket_number = 7;
        golden.record_format = 2; golden.record_max_seq = 10;
        Require(axiom::RangeTombstoneImage::Create(std::move(ranges), axiom::kRecordPageBytes, &golden.range_tombstones).ok(), "range image");
        Require(!golden.save_runmeta_atomic(root.string()), "write golden metadata");
        std::ifstream input(path, std::ios::binary);
        const std::vector<uint8_t> original{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        Require(original.size() >= 72, "short golden metadata");
        axiom::BucketMetadata loaded;
        Require(!loaded.load_from_disk(root.string(), "bucket-7"), "read golden metadata");
        const auto previous = loaded.range_tombstones;
        unsigned failures = 0;
        for (const size_t at : {size_t{24}, size_t{32}, size_t{40}, size_t{56}}) {
            auto bytes = original;
            Store64(bytes.data() + at, at == 56 ? uint64_t{1} << 20 : uint64_t{1} << 32);
            Rehash(bytes);
            { std::ofstream output(path, std::ios::binary | std::ios::trunc);
              output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); Require(bool(output), "write changed metadata"); }
            // Refuse oversized requests before allocating. The old reader is
            // safe to test even when a tiny image declares billions of items.
            allocation_limit = original.size() * sizeof(axiom::ChunkEntry) + axiom::kRecordPageBytes;
            refused_bytes = 0; std::error_code error;
            try { error = loaded.load_from_disk(root.string(), "bucket-7"); }
            catch (const std::bad_alloc&) { /* Report the attempted allocation below. */ }
            allocation_limit = 0;
            if (refused_bytes || error != std::errc::illegal_byte_sequence) {
                ++failures;
                std::cerr << "FAIL count offset=" << at << " allocation_request=" << refused_bytes
                          << " error=" << error.message() << '\n';
            }
            Require(loaded.range_tombstones == previous && loaded.record_max_seq == 10 && loaded.bucket_id == "bucket-7",
                    "failed input changed existing metadata");
        }
        if (failures) return 1;
        { std::ofstream output(path, std::ios::binary | std::ios::trunc);
          output.write(reinterpret_cast<const char*>(original.data()), original.size()); }
        Require(!loaded.load_from_disk(root.string(), "bucket-7") && loaded.range_tombstones->SameReference(*previous),
                "valid metadata no longer loads");
        std::filesystem::remove_all(root);
        std::cout << "PASS input-derived metadata allocation bounds and unchanged failure output\n";
        return 0;
    } catch (const std::exception& error) {
        allocation_limit = 0; std::cerr << "FAIL " << error.what() << " fixture=" << root << '\n'; return 1;
    }
}
