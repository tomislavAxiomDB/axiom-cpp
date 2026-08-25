#include "database.h"

#include <cstdint>
#include <iostream>

int main() {
    using axiom::L0AdmissionDivisorMilli;

    constexpr uint32_t k = 8;
    constexpr uint32_t full = 2;
    const auto check = [](uint64_t actual, uint64_t expected,
                          const char* label) {
        if (actual == expected) return true;
        std::cerr << label << ": expected " << expected
                  << ", got " << actual << '\n';
        return false;
    };
    bool ok = true;

    // Full through F+1 generations: 1 / (3 - 2) == 1.
    ok &= check(L0AdmissionDivisorMilli(0, k, full), 1000, "empty");
    ok &= check(L0AdmissionDivisorMilli(2 * k, k, full), 1000, "at F");
    ok &= check(L0AdmissionDivisorMilli(3 * k, k, full), 1000, "at F+1");

    // Fractional occupancy changes the rate continuously.
    ok &= check(L0AdmissionDivisorMilli(3 * k + 1, k, full), 1125,
                "one eighth over F+1");
    ok &= check(L0AdmissionDivisorMilli(3 * k + 4, k, full), 1500,
                "half over F+1");
    ok &= check(L0AdmissionDivisorMilli(4 * k, k, full), 2000, "F+2");
    ok &= check(L0AdmissionDivisorMilli(5 * k, k, full), 3000, "F+3");
    ok &= check(L0AdmissionDivisorMilli(8 * k, k, full), 6000, "hard cap");

    // Degenerate input is safe, and F at/above the physical maximum simply
    // leaves the inverse portion inactive while the caller retains its stop.
    ok &= check(L0AdmissionDivisorMilli(64, 0, full), 1000, "zero K");
    ok &= check(L0AdmissionDivisorMilli(8 * k, k, 8), 1000,
                "F at cap");

    if (!ok) return 1;
    std::cout << "l0 admission curve tests passed\n";
    return 0;
}
