#include "bucket_metadata.h"
#include "metadata_sst_fixture.h"

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace {
bool fail_file_sync = false;
bool fail_directory_sync = false;
bool capture_syncs = false;
std::vector<char> syncs;
}
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    struct stat st {};
    if (::fstat(fd, &st) != 0) return -1;
    const bool directory = S_ISDIR(st.st_mode);
    if (capture_syncs) syncs.push_back(directory ? 'D' : 'F');
    if (directory ? fail_directory_sync : fail_file_sync) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

namespace {
namespace fs = std::filesystem;
using axiom::BucketMetadata;
using axiom::RangeTombstoneImage;
void Require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
void Check(std::error_code ec) {
    if (ec) throw std::runtime_error(ec.message());
}
RangeTombstoneImage::Ptr Image(uint64_t seq) {
    axiom::RangeTombstoneIndex index;
    const std::vector<axiom::RangeTombstoneView> markers{
        {"", "b", seq}, {"a", "z", seq + 2}, {"a", "c", seq + 4}};
    Require(axiom::RangeTombstoneIndex::Build(markers, 4096, &index).ok(), "build ranges");
    RangeTombstoneImage::Ptr result;
    Require(RangeTombstoneImage::Create(std::move(index), 4096, &result).ok(), "own ranges");
    return result;
}
BucketMetadata Metadata(uint64_t seq = 10) {
    BucketMetadata result;
    result.bucket_id = "bucket-7";
    result.bucket_number = 7;
    result.record_format = 2;
    result.record_base_seq = 0;
    result.record_max_seq = 100;
    result.range_tombstones = Image(seq);
    return result;
}
fs::path Sidecar(const fs::path& dir, const BucketMetadata& md) {
    std::ostringstream name;
    name << md.bucket_id << ".rdel-" << std::hex << std::setfill('0')
         << std::setw(16) << md.range_tombstones->checksum();
    return dir / name.str();
}
std::vector<uint8_t> Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    Require(bool(in), "open file for read");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void Write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Require(bool(out), "write fixture");
}
void Rechecksum(std::vector<uint8_t>& bytes) {
    uint64_t hash = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < bytes.size() - 8; ++i) {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }
    std::memcpy(bytes.data() + bytes.size() - 8, &hash, 8);
}

void Recovery(const fs::path& dir) {
    fs::create_directories(dir);
    auto md = Metadata();
    capture_syncs = true;
    Check(md.save_runmeta_atomic(dir.string()));
    capture_syncs = false;
    Require(syncs == std::vector<char>({'F', 'D', 'F', 'D'}),
            "sidecar file/directory must precede metadata file/directory sync");
    BucketMetadata loaded;
    Check(loaded.load_from_disk(dir.string(), md.bucket_id));
    Require(loaded.sstable_ids.empty() && loaded.chunks.empty(), "range-only run gained point files");
    Require(loaded.range_tombstones && loaded.range_tombstones->SameReference(*md.range_tombstones),
            "range-only reference did not recover");
    Require(loaded.range_tombstones->index().CoveringSequence("a") == uint64_t{14} &&
            loaded.range_tombstones->index().CoveringSequence("m") == uint64_t{12} &&
            !loaded.range_tombstones->index().CoveringSequence("z"), "range coverage changed on reopen");
    const auto before = loaded.range_tombstones;
    const auto path = Sidecar(dir, md);
    const auto original = Read(path);
    const auto rmeta_path = dir / "bucket-7.rmeta";
    const auto original_meta = Read(rmeta_path);
    fs::remove(path);
    Require(bool(loaded.load_from_disk(dir.string(), md.bucket_id)), "missing sidecar accepted");
    Require(loaded.range_tombstones == before, "failed recovery changed existing ownership");
    Write(path, original);
    auto corrupt = original;
    corrupt[32] ^= 1;
    Write(path, corrupt);
    Require(bool(loaded.load_from_disk(dir.string(), md.bucket_id)), "corrupt sidecar accepted");
    // A valid sidecar from another incarnation is still invalid for this ref.
    std::vector<uint8_t> other;
    auto other_image = Image(50);
    Require(axiom::EncodeRangeTombstones(other_image->index(), 4096, &other).ok(), "encode other image");
    Write(path, other);
    Require(bool(loaded.load_from_disk(dir.string(), md.bucket_id)), "wrong incarnation sidecar accepted");
    Write(path, original);
    for (size_t field : {size_t{32}, size_t{24}, size_t{16}}) {
        auto bad = original_meta;
        bad[bad.size() - field] ^= 1;
        Rechecksum(bad);
        Write(rmeta_path, bad);
        Require(bool(loaded.load_from_disk(dir.string(), md.bucket_id)), "invalid sidecar reference accepted");
    }
    Write(rmeta_path, original_meta);
    auto invalid = md;
    invalid.record_base_seq = 11;
    Require(bool(invalid.save_runmeta_atomic(dir.string())) && Read(rmeta_path) == original_meta,
            "out-of-run marker replaced committed metadata");
    Check(loaded.load_from_disk(dir.string(), md.bucket_id));
    auto trimmed = loaded.trim_sstable_prefix(0);
    Require(trimmed && trimmed->range_tombstones == loaded.range_tombstones,
            "metadata copy duplicated or dropped range ownership");
}

void CommitFailure(const fs::path& dir) {
    fs::create_directories(dir);
    auto old = Metadata();
    Check(old.save_runmeta_atomic(dir.string()));
    const auto path = dir / "bucket-7.rmeta";
    const auto previous = Read(path);
    auto next = Metadata(20);
    fail_file_sync = true;
    Require(bool(next.save_runmeta_atomic(dir.string())), "sidecar fsync failure ignored");
    fail_file_sync = false;
    Require(Read(path) == previous && !fs::exists(Sidecar(dir, next)), "failed sidecar replaced commit");
    fail_directory_sync = true;
    Require(bool(next.save_runmeta_atomic(dir.string())), "sidecar directory sync failure ignored");
    fail_directory_sync = false;
    Require(Read(path) == previous, "failed directory barrier replaced commit");
    // The renamed sidecar survived the failed barrier; retry must still sync
    // it before publishing metadata, without changing the old image in place.
    syncs.clear();
    capture_syncs = true;
    Check(next.save_runmeta_atomic(dir.string()));
    capture_syncs = false;
    Require(syncs == std::vector<char>({'D', 'F', 'D'}), "retry omitted sidecar directory barrier");
    BucketMetadata loaded;
    Check(loaded.load_from_disk(dir.string(), next.bucket_id));
    Require(loaded.range_tombstones->SameReference(*next.range_tombstones), "retry did not commit new image");
}

void FragmentsAndRetirement(const fs::path& dir, uint64_t file_number = 0) {
    fs::create_directories(dir);
    auto first = Metadata();
    first.file_number = file_number;
    first.point_max_seq = 10;
    first.sstable_ids = {0};
    first.valid_pages_bitmap.resize(BucketMetadata::PAGES_PER_SSTABLE / 8);
    first.published_key_ranges = {{{'a'}, {'b'}}};
    WriteMetadataFixtureSst(axiom::SstablePath(dir.string(), first.bucket_id, 0, file_number), 1);
    WriteMetadataFixtureSst(axiom::SstablePath(dir.string(), first.bucket_id, 1, file_number), 1);
    auto second = first;
    second.point_max_seq = 12;
    second.sstable_ids = {1};
    second.published_key_ranges = {{{'c'}, {'d'}}};
    Check(first.save_runmeta_fragment_atomic(dir.string(), 0));
    Check(second.save_runmeta_fragment_atomic(dir.string(), 1));
    Check(BucketMetadata::save_runmeta_manifest_atomic(dir.string(), first.bucket_id, {0, 1}));
    BucketMetadata loaded;
    Check(loaded.load_from_disk(dir.string(), first.bucket_id));
    Require(loaded.range_tombstones->count() == 3 && loaded.sstable_ids.size() == 2,
            "fragment assembly duplicated ranges or lost points");
    Require(loaded.file_number == file_number, "fragment assembly lost its physical identity");
    Require(loaded.point_max_seq == (file_number ? 12 : UINT64_MAX),
            "fragment assembly underestimated the point sequence bound");
    const auto pinned = loaded.range_tombstones;
    auto suffix = loaded.trim_sstable_prefix(1);
    Require(suffix && suffix->sstable_ids == std::vector<uint64_t>{1} &&
            suffix->range_tombstones == pinned && suffix->file_number == file_number,
            "point-prefix retirement dropped range/file ownership");
    Require(suffix->point_max_seq == loaded.point_max_seq,
            "point-prefix retirement lost its conservative sequence bound");
    if (file_number) {
        second.point_max_seq = UINT64_MAX;
        Check(second.save_runmeta_fragment_atomic(dir.string(), 1));
        BucketMetadata mixed;
        Check(mixed.load_from_disk(dir.string(), first.bucket_id));
        Require(mixed.point_max_seq == UINT64_MAX,
                "unknown fragment bound became a known bound");
        second.point_max_seq = 12;
        Check(second.save_runmeta_fragment_atomic(dir.string(), 1));
    }
    second.file_number = file_number + 1;
    Check(second.save_runmeta_fragment_atomic(dir.string(), 1));
    Require(bool(loaded.load_from_disk(dir.string(), first.bucket_id)) &&
            loaded.file_number == file_number && loaded.range_tombstones == pinned,
            "inconsistent physical fragment identities were accepted");
    second.file_number = file_number;
    second.range_tombstones = Image(30);
    Check(second.save_runmeta_fragment_atomic(dir.string(), 1));
    Require(bool(loaded.load_from_disk(dir.string(), first.bucket_id)) && loaded.range_tombstones == pinned,
            "inconsistent fragment range ownership was accepted");
    second.range_tombstones = first.range_tombstones;
    Check(second.save_runmeta_fragment_atomic(dir.string(), 1));
    Check(loaded.finalize_runmeta_atomic(dir.string()));
    Require(fs::exists(Sidecar(dir, first)) && !fs::exists(dir / "bucket-7.rmanifest"),
            "fragment finalization deleted its live range sidecar");
    auto neighbor = Metadata();
    neighbor.bucket_id = "bucket-70";
    neighbor.bucket_number = 70;
    Check(neighbor.save_runmeta_atomic(dir.string()));
    fs::remove(dir / "bucket-7.rmeta");
    Check(BucketMetadata::remove_range_sidecars(dir.string(), first.bucket_id));
    Require(!fs::exists(Sidecar(dir, first)) && fs::exists(Sidecar(dir, neighbor)),
            "sidecar retirement removed a neighboring bucket");
    Require(pinned->index().Covers("a", 9), "a reader lost its immutable range image after unlink");
    for (const auto& entry : fs::directory_iterator(dir))
        Require(entry.path().filename().string().find("bucket-7.rdel-") != 0,
                "retirement left an obsolete sidecar incarnation");
}

void PointSequenceBounds(const fs::path& dir) {
    fs::create_directories(dir);
    auto md = Metadata();
    md.file_number = 19;
    md.point_max_seq = 0; // A range-only run contains no point versions.
    const auto path = dir / "bucket-7.rmeta";
    BucketMetadata loaded;
    for (uint64_t bound : {uint64_t{0}, uint64_t{12}, md.record_max_seq}) {
        md.point_max_seq = bound;
        Check(md.save_runmeta_atomic(dir.string()));
        const auto bytes = Read(path);
        uint32_t version = 0;
        std::memcpy(&version, bytes.data() + 8, sizeof(version));
        Require(version == 7, "known point bound not persisted in v7");
        Check(loaded.load_from_disk(dir.string(), md.bucket_id));
        Require(loaded.point_max_seq == bound && loaded.record_max_seq == md.record_max_seq,
                "point and complete sequence bounds changed on recovery");
    }
    const auto original = Read(path);
    md.point_max_seq = md.record_max_seq + 1;
    Require(bool(md.save_runmeta_atomic(dir.string())) && Read(path) == original,
            "invalid point bound replaced committed metadata");
    auto corrupt = original;
    std::memcpy(corrupt.data() + corrupt.size() - 16, &md.point_max_seq, sizeof(uint64_t));
    Rechecksum(corrupt);
    Write(path, corrupt);
    Require(bool(loaded.load_from_disk(dir.string(), md.bucket_id)) &&
            loaded.point_max_seq == md.record_max_seq,
            "invalid point bound replaced reader metadata");
    md.point_max_seq = UINT64_MAX;
    Check(md.save_runmeta_atomic(dir.string()));
    Check(loaded.load_from_disk(dir.string(), md.bucket_id));
    Require(loaded.point_max_seq == UINT64_MAX, "v6 did not retain conservative unknown bound");
}

void PhysicalIdentities(const fs::path& root) {
    for (bool ranges : {false, true}) {
        const auto dir = root / (ranges ? "ranges" : "points");
        fs::create_directories(dir);
        auto md = Metadata();
        if (!ranges) md.range_tombstones.reset();
        md.sstable_ids = {0, UINT64_C(0x100000005)};
        Check(md.save_runmeta_atomic(dir.string()));
        const auto legacy = Read(dir / "bucket-7.rmeta");
        uint32_t version = 0;
        std::memcpy(&version, legacy.data() + 8, sizeof(version));
        Require(version == (ranges ? 5u : 4u), "legacy metadata format changed");
        Require(md.get_sstable_path(0, dir.string()) == (dir / "bucket-7-0000.sst").string(),
                "legacy SST pathname changed");
        md.file_number = UINT64_C(0x1000000000009);
        for (uint64_t sid : md.sstable_ids)
            WriteMetadataFixtureSst(axiom::SstablePath(dir.string(), md.bucket_id, sid, md.file_number), 1);
        Check(md.save_runmeta_atomic(dir.string()));
        BucketMetadata loaded;
        Check(loaded.load_from_disk(dir.string(), md.bucket_id));
        Require(loaded.file_number == md.file_number &&
                bool(loaded.range_tombstones) == ranges && loaded.sstable_ids == md.sstable_ids,
                "v6 round trip lost file or range identity");
        for (size_t page : {size_t{0}, BucketMetadata::PAGES_PER_SSTABLE}) {
            const auto path = loaded.get_sstable_path(page, dir.string());
            Require(axiom::ParsePhysicalFileNumber(fs::path(path).filename().string()) == md.file_number,
                    "64-bit physical SST identity did not parse");
        }
        const auto old_path = loaded.get_sstable_path(0, dir.string());
        ++md.file_number;
        Require(old_path != md.get_sstable_path(0, dir.string()),
                "a reused routing slot aliases the old physical file");
        const auto original = Read(dir / "bucket-7.rmeta");
        for (uint64_t invalid : {uint64_t{0}, UINT64_MAX}) {
            auto bad = original;
            std::memcpy(bad.data() + bad.size() - 16, &invalid, sizeof(invalid));
            Rechecksum(bad);
            Write(dir / "bucket-7.rmeta", bad);
            Require(bool(loaded.load_from_disk(dir.string(), md.bucket_id)) &&
                    loaded.get_sstable_path(0, dir.string()) == old_path,
                    "invalid physical identity replaced a reader's metadata");
        }
        Write(dir / "bucket-7.rmeta", original);
    }
    Require(!axiom::ParsePhysicalFileNumber("bucket-7-0000.sst") &&
            !axiom::ParsePhysicalFileNumber("bucket-7-f0000000000000000-0000.sst") &&
            !axiom::ParsePhysicalFileNumber("bucket-7-f0000000000000001-0000.sst.extra"),
            "nonphysical or malformed name classified as a modern SST");
    const std::string long_root(600, 'p');
    Require(axiom::SstablePath(long_root, "bucket-7", 0, 1).size() == long_root.size() + 36,
            "physical naming truncated a long root");
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() /
        ("axiom-range-metadata-" + std::to_string(::getpid()));
    try {
        const auto before = axiom::GetTrackedHeapSnapshot();
        Recovery(root / "recovery");
        CommitFailure(root / "failure");
        FragmentsAndRetirement(root / "fragments");
        FragmentsAndRetirement(root / "physical-fragments", UINT64_C(0x1000000000009));
        PhysicalIdentities(root / "physical-identities");
        PointSequenceBounds(root / "point-sequence-bounds");
        const auto after = axiom::GetTrackedHeapSnapshot();
        for (auto tag : {axiom::TrackedHeapTag::kRangeTombstones,
                         axiom::TrackedHeapTag::kRangeTombstoneIo}) {
            Require(after.Get(tag).allocation_calls > before.Get(tag).allocation_calls,
                    "range allocations escaped the memory ledger");
            Require(after.Get(tag).current_requested_bytes == before.Get(tag).current_requested_bytes,
                    "range ownership leaked after retirement");
        }
        std::cout << "range metadata ownership and recovery passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "; fixture=" << root << '\n';
        return 1;
    }
}
