#include "bucket_metadata.h"
#include "runmeta_extent_fixture.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

// Checks that retained historical corpus inputs exercise successful decoding,
// not only rejection. The general fuzzer then mutates these accepted layouts.
int main(int argc, char** argv) {
    if (argc < 3) return 2;
    try {
        const std::filesystem::path root(argv[1]);
        if (!root.is_absolute() || !std::filesystem::create_directory(root))
            throw std::runtime_error("fresh absolute output directory required");
        PrepareRunmetaExtentFixture(root);
        for (int n = 2; n < argc; ++n) {
            std::ifstream input(argv[n], std::ios::binary);
            if (!input) throw std::runtime_error("cannot open seed");
            std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            if (bytes.empty()) throw std::runtime_error("empty seed");
            const auto mode = bytes.front();
            bytes.erase(bytes.begin());
            if (mode % 2 && bytes.size() >= 8) {
                uint64_t checksum = UINT64_C(1469598103934665603);
                for (size_t i = 0; i < bytes.size() - 8; ++i) { checksum ^= bytes[i]; checksum *= UINT64_C(1099511628211); }
                for (unsigned i = 0; i < 8; ++i) bytes[bytes.size() - 8 + i] = uint8_t(checksum >> (8 * i));
            }
            const auto path = root / "bucket-7.rmeta";
            { std::ofstream output(path, std::ios::binary | std::ios::trunc);
              output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
              output.close();
              if (!output) throw std::runtime_error("cannot write fixture"); }
            axiom::BucketMetadata metadata;
            const auto error = metadata.load_from_disk(root.string(), "bucket-7");
            if (error || !metadata.runmeta_encoded_bytes().has_value() || metadata.sstable_ids.empty())
                throw std::runtime_error(std::string("historical seed rejected: ") + argv[n] + ": " + error.message());
            std::ifstream reread(path, std::ios::binary);
            const std::vector<uint8_t> after{std::istreambuf_iterator<char>(reread), std::istreambuf_iterator<char>()};
            if (after != bytes) throw std::runtime_error("reader changed input");
            std::cout << "ACCEPT " << std::filesystem::path(argv[n]).filename().string()
                      << " ssts=" << metadata.sstable_ids.size() << " record=" << metadata.record_format
                      << " page=" << metadata.page_format << '\n';
        }
        std::cout << "PASS accepted=" << argc - 2 << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
