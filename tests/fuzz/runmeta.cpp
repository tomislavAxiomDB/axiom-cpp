#include "bucket_metadata.h"
#include "record_page.h"
#include "runmeta_extent_fixture.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace {
void Check(bool ok) { if (!ok) std::abort(); }
struct Fixture {
    std::filesystem::path root;
    Fixture() {
        char name[] = "/tmp/axiom-runmeta-parser-XXXXXX";
        Check(mkdtemp(name) != nullptr); root = name;
        PrepareRunmetaExtentFixture(root);
        axiom::RangeTombstoneIndex ranges;
        Check(axiom::RangeTombstoneIndex::Build({{"", "b", 10}, {"a", "z", 12}, {"a", "c", 14}},
                                              axiom::kRecordPageBytes, &ranges).ok());
        axiom::BucketMetadata metadata;
        metadata.bucket_id = "bucket-7"; metadata.bucket_number = 7;
        metadata.record_format = 2; metadata.record_max_seq = 100;
        Check(axiom::RangeTombstoneImage::Create(std::move(ranges), axiom::kRecordPageBytes, &metadata.range_tombstones).ok());
        Check(!metadata.save_runmeta_atomic(root.string()));
    }
    ~Fixture() { std::filesystem::remove_all(root); }
};
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static Fixture fixture;
    std::vector<uint8_t> bytes(data + (size != 0), data + size);
    if (size && data[0] % 2 && bytes.size() >= 8) {
        uint64_t checksum = UINT64_C(1469598103934665603);
        for (size_t i = 0; i < bytes.size() - 8; ++i) { checksum ^= bytes[i]; checksum *= UINT64_C(1099511628211); }
        for (unsigned i = 0; i < 8; ++i) bytes[bytes.size() - 8 + i] = uint8_t(checksum >> (8 * i));
    }
    const auto path = fixture.root / "bucket-7.rmeta";
    { std::ofstream output(path, std::ios::binary | std::ios::trunc);
      output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); Check(bool(output)); }
    axiom::BucketMetadata metadata;
    metadata.bucket_id = "unchanged"; metadata.record_max_seq = 77; metadata.sstable_ids = {123};
    const auto error = metadata.load_from_disk(fixture.root.string(), "bucket-7");
    if (error) Check(metadata.bucket_id == "unchanged" && metadata.record_max_seq == 77 &&
                     metadata.sstable_ids.size() == 1 && metadata.sstable_ids.front() == 123);
    else Check(metadata.bucket_id == "bucket-7" && metadata.runmeta_encoded_bytes().has_value());
    std::ifstream input(path, std::ios::binary);
    const std::vector<uint8_t> after{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    Check(after == bytes);
    return 0;
}
