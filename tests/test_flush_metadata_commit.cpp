#include "bucket_id_allocator.h"
#include "flush.h"
#include "flush_sort_executor.h"
#include "sorted_run_reader.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace {

size_t key_count = 4096;
bool parallel = false;
bool typed = false;
enum class CrashPoint {
    None, Separators, PartialBitmap, BeforeRename, AfterRename, BeforeFormat, AfterFormat
};
CrashPoint crash_point = CrashPoint::None;

bool EndsWith(const char* path, const char* suffix) {
    const size_t n = std::strlen(path), s = std::strlen(suffix);
    return n >= s && std::memcmp(path + n - s, suffix, s) == 0;
}

bool FdEndsWith(int fd, const char* suffix) {
    char descriptor[64], path[4096];
    std::snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", fd);
    const ssize_t size = ::readlink(descriptor, path, sizeof(path) - 1);
    if (size < 0) return false;
    path[size] = '\0';
    return EndsWith(path, suffix);
}

void Require(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

std::array<uint8_t, 8> Key(size_t index) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - i - 1] = static_cast<uint8_t>(index);
        index >>= 8;
    }
    return key;
}

std::vector<uint8_t> Value(size_t index) {
    if (typed && index % 127 == 0) return {}; // A typed point tombstone.
    std::vector<uint8_t> value(134, static_cast<uint8_t>(index));
    const auto key = Key(index);
    std::copy(key.begin(), key.end(), value.begin());
    return value;
}

void FlushChild(const std::filesystem::path& directory, CrashPoint point) {
    axiom::BucketIdAllocator ids(directory.string(), 0, {{0, 0}});
    std::error_code error;
    Require(ids.Load(error) && !error, "initial allocator load failed");
    Require(ids.AllocateForL0(0, key_count - 1, 0, 0, 1, 1, 1, error) ==
                "bucket-0" && !error, "cannot allocate test L0 run");
    axiom::Memtable table(32u << 20, 160);
    for (size_t i = key_count; i-- > 0;) {
        const auto key = Key(i);
        const auto value = Value(i);
        Require(table.Put(key.data(), key.size(), value.data(), value.size(), i,
                    typed && i % 127 == 0 ? axiom::RecordType::kDelete : axiom::RecordType::kPut) ==
                    axiom::Memtable::PutResult::kInserted, "test memtable filled");
    }
    std::unique_ptr<axiom::TRLMap> routes;
    std::unique_ptr<axiom::FlushSortExecutor> executor;
    if (parallel) {
        routes = std::make_unique<axiom::TRLMap>(1u << 17, 16, 8);
        executor = std::make_unique<axiom::FlushSortExecutor>(2);
    }
    crash_point = point;
    // Exercise both the serial split-file writer and parallel flush's shared
    // atomic run writer. Parallel assembly's unchanged 512KiB workspace bound
    // needs fewer than one chunk per page at 65K keys; sixteen-page chunks
    // still force many inter-chunk separators and a multi-byte bitmap.
    auto metadata = axiom::FlushMemtables({&table}, "bucket-0", directory.string(),
        16, parallel ? 16 : 1, 3, routes.get(), error, executor.get(), false, 0,
        typed ? axiom::kTypedRecordFormat : axiom::kLegacyRecordFormat);
    Require(metadata && !error, "flush failed: " + error.message());
    Require(metadata->chunks.size() > 8 &&
                metadata->chunk_separators.size() + 1 == metadata->chunks.size(),
            "fixture did not produce the required fences");
    Require(point == CrashPoint::None, "requested crash boundary was not reached");
    ids.NotifyL0Complete(0);
    ::_exit(0);
}

void CheckCase(const std::filesystem::path& directory, CrashPoint point,
               int expected_exit, bool committed) {
    std::filesystem::create_directories(directory);
    const pid_t child = ::fork();
    Require(child >= 0, "fork failed");
    if (child == 0) FlushChild(directory, point);
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
                WEXITSTATUS(status) == expected_exit, "wrong crash result");
    const bool bitmap_committed = point == CrashPoint::AfterRename || point == CrashPoint::None;
    Require(std::filesystem::exists(directory / "bucket-0.vpmeta") == bitmap_committed,
            "legacy bitmap committed before the format image: " + directory.string());
    if (typed)
        Require(std::filesystem::exists(directory / "bucket-0.rmeta") == committed,
                "typed recovery commit is missing or premature: " + directory.string());
    size_t sst_files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory))
        sst_files += entry.path().extension() == ".sst";
    Require(sst_files == (parallel ? 2u : 1u),
            "fixture did not use the selected serial/parallel writer");
    if (point == CrashPoint::PartialBitmap)
        Require(std::filesystem::file_size(directory / "bucket-0.vpmeta.tmp") == 1,
                "partial bitmap was not written to the private temporary file");

    axiom::BucketIdAllocator ids(directory.string(), 0, {{0, 0}});
    std::error_code error;
    Require(ids.Load(error) && !error, "recovery allocator load failed");
    Require(ids.GetRecencyOrder().size() == (committed ? 1u : 0u),
            "recovery accepted an unfinished run or lost a committed one");
    if (!committed) {
        for (const auto& entry : std::filesystem::directory_iterator(directory))
            Require(entry.path().filename().string().rfind("bucket-0", 0) != 0,
                    "orphan recovery left files behind before ID reuse");
        Require(ids.AllocateForL0(0, key_count - 1, 0, 0, 1, 1, 1, error) ==
                    "bucket-0" && !error, "orphan ID was not safely reusable");
        return;
    }

    axiom::BucketMetadata metadata;
    Require(!metadata.load_from_disk(directory.string(), "bucket-0"),
            "committed metadata did not pass recovery validation");
    Require(metadata.record_format ==
                (typed ? axiom::kTypedRecordFormat : axiom::kLegacyRecordFormat),
            "recovery decoded the run with the wrong record format");
    Require(metadata.chunks.size() > 8 &&
                metadata.chunk_separators.size() + 1 == metadata.chunks.size(),
            "committed fence image is incomplete");
    if (bitmap_committed)
        Require(!std::filesystem::exists(directory / "bucket-0.vpmeta.tmp"),
                "successful bitmap commit left its temporary image behind");
    axiom::SortedRunReader reader;
    std::vector<std::string> paths;
    for (uint64_t id : metadata.sstable_ids) {
        char name[64];
        std::snprintf(name, sizeof(name), "bucket-0-%04llx.sst",
                      static_cast<unsigned long long>(id));
        paths.push_back((directory / name).string());
    }
    Require(reader.Open(paths,
                        (directory / "bucket-0.vpmeta").string()),
            "cannot open committed data");
    std::vector<uint8_t> key, value;
    for (size_t i = 0; i < key_count; ++i) {
        const auto expected = Key(i);
        Require(reader.Next(key, value) && key.size() == expected.size() &&
                    std::equal(key.begin(), key.end(), expected.begin()) &&
                    value == Value(i) && (!typed ||
                        (reader.LastSequence() == i && axiom::IsDeletion(reader.LastType()) == (i % 127 == 0))),
                "committed value, sequence or deletion mismatch");
    }
    Require(!reader.Next(key, value), "unexpected duplicate output records");
    reader.Close();
    // Legacy post-bitmap crashes use the split image; typed crashes require
    // the authoritative format image. Both retain sparse SST ordinals and
    // support actual fence seeks.
    for (size_t index : {size_t{0}, size_t{1}, key_count / 2 - 1,
                         key_count / 2, key_count / 2 + 1, key_count - 1}) {
        const auto encoded = Key(index);
        const std::vector<uint8_t> expected(encoded.begin(), encoded.end());
        const size_t page = metadata.find_candidate_page(expected);
        Require(page != SIZE_MAX && metadata.is_page_valid(page),
                "committed fence did not locate a record-start page");
        const size_t ordinal = page / 16384;
        Require(ordinal < paths.size() &&
                    metadata.get_sstable_path(page, directory.string()) == paths[ordinal],
                "committed fence lost the physical SST mapping");
        Require(reader.Open(paths, (directory / "bucket-0.vpmeta").string(),
                            true, page, false, nullptr, 4096), "fence seek failed");
        bool found = false;
        while (reader.Next(key, value)) {
            if (key < expected) continue;
            found = key == expected && value == Value(index);
            break;
        }
        Require(found, "committed fence seek returned the wrong value");
        reader.Close();
    }
}

}  // namespace

extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (crash_point == CrashPoint::Separators &&
        (FdEndsWith(fd, ".csmeta") || FdEndsWith(fd, ".csmeta.tmp")))
        ::_exit(91);
    if (crash_point == CrashPoint::PartialBitmap &&
        (FdEndsWith(fd, ".vpmeta.tmp") || FdEndsWith(fd, ".vpmeta"))) {
        if (size <= 1 || __real_write(fd, data, 1) != 1) ::_exit(2);
        ::_exit(92);
    }
    return __real_write(fd, data, size);
}

extern "C" int __real_rename(const char*, const char*);
extern "C" int __wrap_rename(const char* from, const char* to) {
    const bool commit = EndsWith(from, ".vpmeta.tmp") && EndsWith(to, ".vpmeta");
    const bool format = EndsWith(from, ".rmeta.tmp") && EndsWith(to, ".rmeta");
    if (commit && crash_point == CrashPoint::BeforeRename) ::_exit(93);
    if (format && crash_point == CrashPoint::BeforeFormat) ::_exit(95);
    const int result = __real_rename(from, to);
    if (result == 0 && commit && crash_point == CrashPoint::AfterRename) ::_exit(94);
    if (result == 0 && format && crash_point == CrashPoint::AfterFormat) ::_exit(96);
    return result;
}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--parallel") == 0) parallel = true;
        else if (std::strcmp(argv[i], "--typed") == 0) typed = true;
        else Require(false, "unknown option");
    }
    key_count = parallel ? 65536 : 4096;
    const auto directory = std::filesystem::temp_directory_path() /
        ("axiom-flush-metadata-commit-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{directory};
    if (typed) {
        CheckCase(directory / "before-format", CrashPoint::BeforeFormat, 95, false);
        CheckCase(directory / "after-format", CrashPoint::AfterFormat, 96, true);
    }
    CheckCase(directory / "separator-gap", CrashPoint::Separators, 91, false);
    CheckCase(directory / "partial-bitmap", CrashPoint::PartialBitmap, 92, typed);
    CheckCase(directory / "before-commit", CrashPoint::BeforeRename, 93, typed);
    CheckCase(directory / "after-commit", CrashPoint::AfterRename, 94, true);
    CheckCase(directory / "complete", CrashPoint::None, 0, true);
    std::cout << "flush metadata commit crash boundaries passed\n";
}
