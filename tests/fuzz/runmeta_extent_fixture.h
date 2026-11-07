#pragma once
#include "record_page.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

// Optional, test-owned sparse files with the sizes recorded from qualified
// historical runs. Metadata loading only stats these files; SST decoding has
// its own fixture. No production validation is intercepted or bypassed.
inline void PrepareRunmetaExtentFixture(const std::filesystem::path& root) {
    const char* specification = std::getenv("AXIOM_RUNMETA_EXTENT_FIXTURE");
    if (!specification) return;
    if (!std::filesystem::path(specification).is_absolute())
        throw std::runtime_error("absolute runmeta extent fixture required");
    std::ifstream input(specification);
    if (!input) throw std::runtime_error("cannot open runmeta extent fixture");
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream fields(line);
        std::string name, extra;
        uint64_t bytes = 0;
        if (!(fields >> name >> bytes) || (fields >> extra) ||
            std::filesystem::path(name).filename() != name ||
            name.compare(0, 9, "bucket-7-") != 0 ||
            std::filesystem::path(name).extension() != ".sst" ||
            bytes == 0 || bytes % axiom::kRecordPageBytes ||
            bytes > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
            throw std::runtime_error("invalid runmeta extent fixture entry");
        const auto path = root / name;
        { std::ofstream output(path, std::ios::binary | std::ios::trunc);
          if (!output) throw std::runtime_error("cannot create runmeta extent file"); }
        std::filesystem::resize_file(path, bytes);
    }
    if (!input.eof()) throw std::runtime_error("cannot read runmeta extent fixture");
}
