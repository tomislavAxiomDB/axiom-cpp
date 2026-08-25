#include "bucket_metadata.h"
#include "fence_restart.h"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: " << argv[0] << " DATA_DIRECTORY\n";
        return 2;
    }
    const std::filesystem::path directory = argv[1];
    std::set<std::string> bucket_ids;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        const auto ext = entry.path().extension().string();
        if (ext == ".rmeta" || ext == ".bmeta")
            bucket_ids.insert(entry.path().stem().string());
    }
    if (ec) {
        std::cerr << "directory scan failed: " << ec.message() << '\n';
        return 1;
    }

    uint64_t buckets = 0;
    uint64_t chunks = 0;
    uint64_t separators = 0;
    uint64_t legacy_bytes = 0;
    uint64_t direct_bytes = 0;
    uint64_t winning_direct_bytes = 0;
    uint64_t winning_legacy_bytes = 0;
    uint64_t wins = 0;
    uint64_t ties = 0;
    uint64_t losses = 0;
    uint64_t encode_failures = 0;

    for (const std::string& bucket_id : bucket_ids) {
        axiom::BucketMetadata metadata;
        if (const std::error_code load =
                metadata.load_from_disk(directory.string(), bucket_id);
            load) {
            std::cerr << "metadata load failed bucket=" << bucket_id
                      << " error=" << load.message() << '\n';
            return 1;
        }
        ++buckets;
        for (const axiom::ChunkEntry& chunk : metadata.chunks) {
            ++chunks;
            separators += chunk.num_separators;
            legacy_bytes += chunk.compressed_data.size();
            std::vector<uint8_t> stream;
            if (!metadata.decompress_chunk_data_into(chunk, stream)) {
                std::cerr << "separator decode failed bucket=" << bucket_id
                          << '\n';
                return 1;
            }
            if (chunk.num_separators == 0) {
                ++losses;
                continue;
            }
            std::vector<uint8_t> direct;
            if (!axiom::EncodeRestartFence(
                    stream.data(), stream.size(), chunk.num_separators,
                    &direct)) {
                ++encode_failures;
                continue;
            }
            direct_bytes += direct.size();
            if (direct.size() < chunk.compressed_data.size()) {
                ++wins;
                winning_direct_bytes += direct.size();
                winning_legacy_bytes += chunk.compressed_data.size();
            } else if (direct.size() == chunk.compressed_data.size()) {
                ++ties;
                winning_direct_bytes += direct.size();
                winning_legacy_bytes += chunk.compressed_data.size();
            } else {
                ++losses;
            }
        }
    }

    const uint64_t selected_bytes =
        legacy_bytes - winning_legacy_bytes + winning_direct_bytes;
    const double selection_pct = chunks
        ? 100.0 * static_cast<double>(wins + ties) / chunks : 0.0;
    const double saved_pct = legacy_bytes
        ? 100.0 * static_cast<double>(legacy_bytes - selected_bytes) /
              legacy_bytes
        : 0.0;
    std::cout << "buckets=" << buckets
              << " chunks=" << chunks
              << " separators=" << separators
              << " wins=" << wins
              << " ties=" << ties
              << " losses=" << losses
              << " encode_failures=" << encode_failures
              << " selected_pct=" << selection_pct
              << " legacy_bytes=" << legacy_bytes
              << " direct_candidate_bytes=" << direct_bytes
              << " selected_bytes=" << selected_bytes
              << " saved_bytes=" << (legacy_bytes - selected_bytes)
              << " saved_pct=" << saved_pct << '\n';
    return 0;
}
