#include "bucket_metadata.h"
#include "metadata_sst_fixture.h"
#include "fence_restart.h"
#include "varint.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

std::vector<uint8_t> Key64(uint64_t value) {
    std::vector<uint8_t> key(8);
    for (int i = 7; i >= 0; --i) {
        key[static_cast<size_t>(i)] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return key;
}

std::vector<uint8_t> MakeStream(
    const std::vector<std::vector<uint8_t>>& separators) {
    std::vector<uint8_t> stream;
    for (const auto& separator : separators) {
        uint8_t length[axiom::VARINT_MAX_BYTES];
        const size_t encoded =
            axiom::EncodeVarint(length, sizeof(length),
                                static_cast<uint32_t>(separator.size()));
        stream.insert(stream.end(), length, length + encoded);
        stream.insert(stream.end(), separator.begin(), separator.end());
    }
    return stream;
}

uint32_t ReferenceOrdinal(
    const std::vector<std::vector<uint8_t>>& separators,
    const std::vector<uint8_t>& query) {
    uint32_t ordinal = 0;
    while (ordinal < separators.size() && separators[ordinal] <= query)
        ++ordinal;
    return ordinal;
}

bool CheckDirectSearch(const std::vector<std::vector<uint8_t>>& separators,
                       const std::vector<std::vector<uint8_t>>& queries) {
    const auto stream = MakeStream(separators);
    std::vector<uint8_t> direct;
    if (!axiom::EncodeRestartFence(stream.data(), stream.size(),
                                   static_cast<uint32_t>(separators.size()),
                                   &direct) ||
        !axiom::IsRestartFenceBlob(direct)) {
        std::cerr << "restart fence encode failed\n";
        return false;
    }
    std::vector<uint8_t> decoded;
    if (!axiom::DecodeRestartFence(direct, &decoded) || decoded != stream) {
        std::cerr << "restart fence lossless decode mismatch\n";
        return false;
    }
    for (const auto& query : queries) {
        const auto got = axiom::FindRestartFencePageOrdinal(direct, query);
        const uint32_t expected = ReferenceOrdinal(separators, query);
        if (!got || *got != expected) {
            std::cerr << "restart predecessor mismatch: got="
                      << (got ? std::to_string(*got) : "failure")
                      << " expected=" << expected << '\n';
            return false;
        }
    }
    return true;
}

bool CheckSeparatorOrdering() {
    std::vector<std::vector<uint8_t>> keys{{}, {0}, {0, 0}, {0x7f}, {0x80}, {0xff}};
    uint64_t random = 0x6ac1e58072bd39f4ULL;
    for (size_t n = 0; n < 384; ++n) {
        std::vector<uint8_t> key(n % 97, 0);
        for (size_t i = n % 3 ? 0 : std::min<size_t>(key.size(), 24); i < key.size(); ++i) {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            key[i] = static_cast<uint8_t>(random);
        }
        keys.push_back(std::move(key));
    }
    axiom::BucketMetadata metadata;
    for (const auto& a : keys) {
        for (const auto& b : keys) {
            const int order = metadata.compare_key_to_separator(a, b.data(), b.size());
            if ((order < 0) != (a < b) || (order > 0) != (a > b)) {
                std::cerr << "binary separator byte-order mismatch\n";
                return false;
            }
        }
    }
    return true;
}

template <typename Bitmap>
void SetValid(Bitmap* bitmap, size_t page) {
    if (bitmap->size() <= page / 8) bitmap->resize(page / 8 + 1, 0);
    (*bitmap)[page / 8] |= static_cast<uint8_t>(1u << (page % 8));
}

}  // namespace

int main() {
    if (!CheckSeparatorOrdering()) return 1;
    if (!axiom::RestartFenceEnabled()) {
        std::cerr << "test requires AXIOM_FENCE_RESTART=1\n";
        return 1;
    }

    // A single-page chunk has no separators but still carries an unambiguous
    // restart blob in restart mode; there is no legacy-format exception.
    std::vector<uint8_t> empty_direct;
    if (!axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &empty_direct) ||
        !axiom::IsRestartFenceBlob(empty_direct)) {
        std::cerr << "zero-separator restart fence encode failed\n";
        return 1;
    }
    std::vector<uint8_t> empty_decoded{0xff};
    const auto empty_ordinal =
        axiom::FindRestartFencePageOrdinal(empty_direct, {0x42});
    if (!axiom::DecodeRestartFence(empty_direct, &empty_decoded) ||
        !empty_decoded.empty() || !empty_ordinal || *empty_ordinal != 0) {
        std::cerr << "zero-separator restart fence semantics changed\n";
        return 1;
    }
    std::vector<uint8_t> bounded_empty;
    bool hit_limit = false;
    if (!axiom::EncodeRestartFence(nullptr, 0, 0, &bounded_empty,
                                   empty_direct.size(), &hit_limit) ||
        hit_limit || bounded_empty != empty_direct ||
        axiom::EncodeRestartFence(nullptr, 0, 0, &bounded_empty,
                                  empty_direct.size() - 1, &hit_limit) ||
        !hit_limit) {
        std::cerr << "zero-separator restart fence size bound is incorrect\n";
        return 1;
    }

    std::vector<std::vector<uint8_t>> fixed;
    for (uint64_t i = 0; i < 127; ++i) fixed.push_back(Key64(100 + i * 10));
    std::vector<std::vector<uint8_t>> fixed_queries{Key64(0), Key64(99)};
    for (uint64_t i = 0; i < 127; ++i) {
        fixed_queries.push_back(Key64(100 + i * 10));       // equality advances
        fixed_queries.push_back(Key64(100 + i * 10 + 1));  // between separators
    }
    fixed_queries.push_back(Key64(1000000));
    if (!CheckDirectSearch(fixed, fixed_queries)) return 1;

    std::vector<std::vector<uint8_t>> variable;
    for (unsigned i = 0; i < 83; ++i) {
        const std::string key = "tenant/alpha/object/" +
                                std::to_string(1000 + i * 7);
        variable.emplace_back(key.begin(), key.end());
    }
    std::vector<std::vector<uint8_t>> variable_queries{
        {'a'}, variable.front(), variable[31], variable[32], variable.back(),
        {'z'}};
    if (!CheckDirectSearch(variable, variable_queries)) return 1;

    // Real Axiom separators are minimal distinguishing prefixes. This shape
    // is deliberately close to a TurtleKV chunk and must activate the direct
    // representation rather than merely proving a synthetic 8-byte delta arm.
    std::vector<std::vector<uint8_t>> short_prefixes;
    for (uint32_t i = 0; i < 1023; ++i) {
        const uint32_t value = 0x1000 + i * 83;
        std::vector<uint8_t> separator;
        if (value < 0x10000) {
            separator = {static_cast<uint8_t>(value >> 8),
                         static_cast<uint8_t>(value)};
        } else {
            separator = {static_cast<uint8_t>(value >> 16),
                         static_cast<uint8_t>(value >> 8),
                         static_cast<uint8_t>(value)};
        }
        short_prefixes.push_back(std::move(separator));
    }
    const auto short_stream = MakeStream(short_prefixes);
    std::vector<uint8_t> short_legacy;
    std::vector<uint8_t> short_selected;
    if (!axiom::BuildFenceBlob(short_stream.data(), short_stream.size(),
                               short_prefixes.size(), 1, false,
                               &short_legacy) ||
        !axiom::BuildFenceBlob(short_stream.data(), short_stream.size(),
                               short_prefixes.size(), 1, true,
                               &short_selected) ||
        !axiom::IsRestartFenceBlob(short_selected)) {
        std::cerr << "short-prefix workload did not select restart fences\n";
        return 1;
    }
    if (!CheckDirectSearch(short_prefixes,
                           {short_prefixes.front(), short_prefixes[31],
                            short_prefixes[32], short_prefixes.back()}))
        return 1;

    const auto stream = MakeStream(fixed);
    std::vector<uint8_t> direct;
    std::vector<uint8_t> legacy;
    std::vector<uint8_t> selected;
    if (!axiom::EncodeRestartFence(stream.data(), stream.size(),
                                   static_cast<uint32_t>(fixed.size()),
                                   &direct) ||
        !axiom::BuildFenceBlob(stream.data(), stream.size(), fixed.size(), 1,
                               false, &legacy) ||
        !axiom::BuildFenceBlob(stream.data(), stream.size(), fixed.size(), 1,
                               true, &selected) ||
        selected != direct || !axiom::IsRestartFenceBlob(selected)) {
        std::cerr << "restart mode did not retain its configured format\n";
        return 1;
    }

    // Even a deliberately losing restart representation remains restart.
    const std::vector<std::vector<uint8_t>> one_separator{{0x42}};
    const auto one_stream = MakeStream(one_separator);
    std::vector<uint8_t> one_restart;
    std::vector<uint8_t> one_legacy;
    if (!axiom::BuildFenceBlob(one_stream.data(), one_stream.size(), 1, 1,
                               true, &one_restart) ||
        !axiom::BuildFenceBlob(one_stream.data(), one_stream.size(), 1, 1,
                               false, &one_legacy) ||
        !axiom::IsRestartFenceBlob(one_restart) ||
        one_restart.size() <= one_legacy.size()) {
        std::cerr << "larger restart candidate was not forced\n";
        return 1;
    }
    const std::vector<uint8_t> malformed{1};
    std::vector<uint8_t> malformed_output;
    if (axiom::BuildFenceBlob(malformed.data(), malformed.size(), 1, 1,
                              true, &malformed_output)) {
        std::cerr << "restart encode failure silently changed formats\n";
        return 1;
    }

    // Exercise ordinal-to-physical-page selection through a deliberately
    // unaligned chunk containing irregular overflow-page holes.
    axiom::BucketMetadata direct_md;
    std::vector<size_t> valid_pages;
    size_t page = 3;
    for (size_t i = 0; i != fixed.size() + 1; ++i) {
        valid_pages.push_back(page);
        SetValid(&direct_md.valid_pages_bitmap, page);
        page += 1 + (i % 4 == 0 ? 2 : (i % 3 == 0 ? 1 : 0));
    }
    axiom::ChunkEntry chunk;
    chunk.start_page_index = valid_pages.front();
    chunk.end_page_index = valid_pages.back() + 1;
    chunk.num_separators = static_cast<uint32_t>(fixed.size());
    chunk.compressed_data = direct;
    direct_md.chunks.push_back(chunk);
    for (const auto& query : fixed_queries) {
        const uint32_t ordinal = ReferenceOrdinal(fixed, query);
        const size_t expected = valid_pages[ordinal];
        const size_t direct_page = direct_md.find_candidate_page(query);
        if (direct_page != expected) {
            std::cerr << "physical page mismatch: direct=" << direct_page
                      << " expected=" << expected << '\n';
            return 1;
        }
    }

    // A blob bearing the direct-format magic is never reinterpreted as zstd or
    // routed approximately when corrupt.
    axiom::BucketMetadata corrupt_md = direct_md;
    corrupt_md.chunks.front().compressed_data[4] = 0xff;
    if (corrupt_md.find_candidate_page(Key64(500)) != SIZE_MAX) {
        std::cerr << "corrupt direct fence did not fail closed\n";
        return 1;
    }

    // The existing run-metadata frame must preserve the opaque direct blob.
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-fence-restart-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{data_dir};
    std::error_code ec;
    std::filesystem::create_directories(data_dir, ec);
    WriteMetadataFixtureSst((data_dir / "bucket-19-0000.sst").string(), fixed.size() + 1);

    axiom::BucketMetadata durable;
    durable.bucket_id = "bucket-19";
    durable.bucket_number = 19;
    durable.sstable_ids = {0};
    durable.published_key_ranges.push_back({fixed.front(), fixed.back()});
    for (size_t i = 0; i != fixed.size() + 1; ++i)
        SetValid(&durable.valid_pages_bitmap, i);
    chunk.start_page_index = 0;
    chunk.end_page_index = fixed.size() + 1;
    chunk.readable_end_page_index = chunk.end_page_index;
    chunk.compressed_data = direct;
    durable.chunks = {chunk};
    if ((ec = durable.save_runmeta_atomic(data_dir.string()))) {
        std::cerr << "direct run-metadata save failed: " << ec.message() << '\n';
        return 1;
    }

    // Publication rejects a chunk whose bytes violate the database-wide mode
    // instead of leaving a mixed database for hot-path format dispatch.
    axiom::BucketMetadata mismatched = durable;
    mismatched.bucket_id = "bucket-20";
    mismatched.bucket_number = 20;
    mismatched.chunks.front().compressed_data = legacy;
    if (!(ec = mismatched.save_runmeta_atomic(data_dir.string()))) {
        std::cerr << "run-metadata publication accepted a legacy chunk in restart mode\n";
        return 1;
    }
    axiom::BucketMetadata reopened;
    if ((ec = reopened.load_from_disk(data_dir.string(), "bucket-19"))) {
        std::cerr << "direct run-metadata reopen failed: " << ec.message() << '\n';
        return 1;
    }
    if (!axiom::IsRestartFenceBlob(reopened.chunks.front().compressed_data) ||
        reopened.chunks.front().compressed_data != direct) {
        std::cerr << "direct blob changed across durable metadata round trip\n";
        return 1;
    }
    for (const auto& query : fixed_queries) {
        if (reopened.find_candidate_page(query) !=
            ReferenceOrdinal(fixed, query)) {
            std::cerr << "reopened direct fence changed candidate page\n";
            return 1;
        }
    }

    std::cout << "restart fence equivalence test passed: direct="
              << direct.size() << " legacy=" << legacy.size()
              << " selected=" << selected.size()
              << " empty=" << empty_direct.size() << '\n';
    return 0;
}
