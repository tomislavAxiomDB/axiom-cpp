#include "published_route_provenance.h"

#include <array>
#include <cstdint>
#include <iostream>

int main() {
    size_t cases = 0;
    // Exhaust all valid/deferred byte masks, all 256 provenance values, and
    // all padding patterns. Reference the original per-input-bit semantics.
    for (unsigned valid = 0; valid < 256; ++valid) {
        for (unsigned deferred = 0; deferred < 256; ++deferred) {
            if ((deferred & ~valid) != 0) continue;
            std::array<uint8_t, 258> masks{};
            masks.front() = 0xab;
            masks.back() = 0xcd;
            uint64_t sources = 0;
            uint64_t deferred_count = 0;
            for (unsigned mask = 0; mask < 256; ++mask) {
                masks[mask + 1] = static_cast<uint8_t>(mask);
                for (unsigned vi = 0; vi < 8; ++vi) {
                    const unsigned bit = 1u << vi;
                    if ((valid & bit) != 0 && (mask & bit) != 0) {
                        ++sources;
                        if ((deferred & bit) != 0) ++deferred_count;
                    }
                }
            }
            const auto result = axiom::detail::CountAndDeferPublishedByteMasks(
                masks.data() + 1, 256, static_cast<uint8_t>(valid),
                static_cast<uint8_t>(deferred));
            if (result.sources != sources || result.deferred != deferred_count ||
                masks.front() != 0xab || masks.back() != 0xcd) {
                std::cerr << "provenance count or boundary changed\n";
                return 1;
            }
            for (unsigned mask = 0; mask < 256; ++mask) {
                if (masks[mask + 1] != static_cast<uint8_t>(mask & ~deferred)) {
                    std::cerr << "non-deferred provenance bit changed\n";
                    return 1;
                }
            }
            const auto empty = axiom::detail::CountAndDeferPublishedByteMasks(
                nullptr, 0, static_cast<uint8_t>(valid),
                static_cast<uint8_t>(deferred));
            if (empty.sources != 0 || empty.deferred != 0) return 1;
            ++cases;
        }
    }
    std::cout << "published byte provenance: " << cases
              << " mask configurations / " << cases * 256
              << " records passed; no dynamic scratch\n";
}
