#include "varint.h"
#include "wal.h"
#include "storage_io.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

void AppendLittleEndian64(std::vector<uint8_t>& out, uint64_t value) {
    for (size_t i = 0; i < sizeof(value); ++i) {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}

void AppendVarint(std::vector<uint8_t>& out, size_t value) {
    std::array<uint8_t, axiom::VARINT_MAX_BYTES> bytes{};
    const size_t written = axiom::EncodeVarint(
        bytes.data(), bytes.size(), static_cast<uint32_t>(value));
    out.insert(out.end(), bytes.begin(), bytes.begin() + written);
}

void AppendRecord(std::vector<uint8_t>& out, uint64_t sequence,
                  const std::vector<uint8_t>& key,
                  const std::vector<uint8_t>& value) {
    AppendLittleEndian64(out, sequence);
    AppendVarint(out, key.size());
    out.insert(out.end(), key.begin(), key.end());
    AppendVarint(out, value.size());
    out.insert(out.end(), value.begin(), value.end());
}

}  // namespace

int main(int argc, char** argv) {
    const bool pool = argc == 2 && std::string(argv[1]) == "--pool";
    if (argc != 1 && !pool) return 2;
    // Keep this wire-format test independent of optional I/O experiments.
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);

    const std::filesystem::path test_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-wal-serialization-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{test_dir};
    std::error_code filesystem_error;
    std::filesystem::remove_all(test_dir, filesystem_error);
    std::filesystem::create_directories(test_dir, filesystem_error);
    if (filesystem_error) {
        std::cerr << "failed to create test directory: "
                  << filesystem_error.message() << '\n';
        return 1;
    }

    // Run the identical wire-format assertions through a direct-I/O pool too.
    // Mount is destroyed before the host-directory cleanup above.
    std::unique_ptr<axiom::storage::Mount> mount;
    const auto logical_root = pool ? test_dir / "logical" : test_dir;
    if (pool) {
        const auto backing = (test_dir / "pool.bin").string();
        axiom::storage::CreatePrewrittenFile(backing, 64ull << 20);
        mount = std::make_unique<axiom::storage::Mount>(
            logical_root.string(), axiom::storage::Options{
                axiom::storage::Backend::PrewrittenFile, backing});
    }
    const std::filesystem::path wal_path = logical_root / "wire.wal";
    const std::vector<uint8_t> key_a{};
    const std::vector<uint8_t> value_a(127, 0xa1);
    const std::vector<uint8_t> key_b(128, 0xb2);
    const std::vector<uint8_t> value_b{};
    const std::vector<uint8_t> key_c(17, 0xc3);
    const std::vector<uint8_t> value_c(16384, 0xd4);

    std::vector<uint8_t> expected;
    AppendLittleEndian64(expected, 5);  // WAL header: first sequence.
    AppendRecord(expected, 5, key_a, value_a);
    AppendRecord(expected, 9, key_b, value_b);
    AppendRecord(expected, 7, key_c, value_c);
    const size_t expected_payload_bytes = expected.size() - sizeof(uint64_t);
    AppendLittleEndian64(expected, 5);  // WAL footer: first sequence.
    AppendLittleEndian64(expected, 9);  // WAL footer: maximum sequence.

    {
        axiom::WALConfig config;
        config.wal_file_path = wal_path.string();
        config.max_bytes_threshold = 1u << 20;
        config.max_entries_threshold = 1000;
        axiom::WAL wal(config);
        if (wal.AppendRaw(key_a.data(), key_a.size(), value_a.data(),
                          value_a.size(), 5)) {
            std::cerr << "first WAL append failed\n";
            return 1;
        }
        {
            auto batch = wal.BeginBatch();
            if (wal.AppendRawBatched(key_b.data(), key_b.size(), value_b.data(),
                                     value_b.size(), 9) ||
                wal.AppendRawBatched(key_c.data(), key_c.size(), value_c.data(),
                                     value_c.size(), 7)) {
                std::cerr << "batched WAL append failed\n";
                return 1;
            }
        }
        if (wal.GetBufferedEntries() != 3 ||
            wal.GetBufferedBytes() != expected_payload_bytes) {
            std::cerr << "WAL buffered accounting mismatch: entries="
                      << wal.GetBufferedEntries() << " bytes="
                      << wal.GetBufferedBytes() << " expected_bytes="
                      << expected_payload_bytes << '\n';
            return 1;
        }
    }

    axiom::storage::ifstream input(wal_path, std::ios::binary);
    const std::vector<uint8_t> actual{
        std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (actual != expected) {
        std::cerr << "WAL wire bytes changed: actual=" << actual.size()
                  << " expected=" << expected.size() << '\n';
        return 1;
    }
    const auto range = axiom::WAL::ReadSequenceNumberRange(wal_path.string());
    if (range.first != 5 || range.second != 9) {
        std::cerr << "WAL sequence range mismatch: first=" << range.first
                  << " last=" << range.second << '\n';
        return 1;
    }

    std::cout << "WAL serialization test passed: bytes=" << actual.size()
              << '\n';
    return 0;
}
