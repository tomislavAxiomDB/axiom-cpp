#pragma once

#include <stdexcept>
#include <string_view>

namespace axiom::test {
// Select only the durability mode of a bounded correctness fixture. The
// existing WAL-off case remains registered separately from its WAL-on case.
inline bool feature_wal_enabled = false;
inline void ParseFeatureWalMode(int argc, char** argv) {
    if (argc == 1) return;
    if (argc != 2 || std::string_view(argv[1]) != "--wal")
        throw std::invalid_argument("expected no arguments or --wal");
    feature_wal_enabled = true;
}
} // namespace axiom::test
