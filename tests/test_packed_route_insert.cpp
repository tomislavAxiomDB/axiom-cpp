#include "packed_route_insert.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace {

void Require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

uint64_t Read(const uint8_t* data, size_t at, unsigned width) {
    uint64_t word = 0;
    for (unsigned bit = 0; bit < width; ++bit)
        word |= uint64_t{(data[(at + bit) / 8] >> ((at + bit) % 8)) & 1u} << bit;
    return word;
}

void Write(uint8_t* data, size_t at, uint64_t word, unsigned width) {
    for (unsigned bit = 0; bit < width; ++bit) {
        const uint8_t mask = static_cast<uint8_t>(1u << ((at + bit) % 8));
        uint8_t& byte = data[(at + bit) / 8];
        byte = static_cast<uint8_t>((byte & ~mask) |
                                    (((word >> bit) & 1u) ? mask : 0));
    }
}

axiom::detail::PackedRouteRunSpan Reference(
    uint8_t* destination, size_t destination_end, const uint8_t* source,
    size_t source_end, uint32_t count, uint32_t requested, unsigned bpe) {
    axiom::detail::PackedRouteRunSpan result;
    if (requested == 0) return result;
    uint32_t first = count;
    const size_t start = source_end - size_t{count} * bpe;
    while (first != 0) {
        if (Read(source, start + size_t{first - 1u} * bpe, 1)) {
            if (result.runends == requested) break;
            ++result.runends;
        }
        --first;
    }
    result.entries = count - first;
    const size_t bits = size_t{result.entries} * bpe;
    for (size_t bit = 0; bit < bits; ++bit)
        Write(destination, destination_end - bits + bit,
              Read(source, source_end - bits + bit, 1), 1);
    return result;
}

size_t CheckCopies() {
    std::mt19937_64 random(0xccc9b41);
    size_t cases = 0;
    for (unsigned bpe = 1; bpe <= 64; ++bpe) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        for (size_t offset = 0; offset < 8; ++offset) {
            for (uint32_t count : {0u, 1u, 2u, 7u, 31u, 65u, 129u}) {
                const size_t bits = size_t{count} * bpe;
                const size_t source_end = offset + bits;
                std::vector<uint8_t> source((source_end + 7u) / 8u);
                for (auto& byte : source) byte = static_cast<uint8_t>(random());
                uint32_t runs = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    const bool end = i + 1u == count || i % (1u + bpe % 17u) == 0;
                    Write(source.data(), offset + size_t{i} * bpe, end, 1);
                    runs += end;
                }
                for (uint32_t requested : {0u, 1u, 2u, 3u, runs, runs + 1u}) {
                    for (size_t shift = 0; shift < 8; ++shift) {
                        const size_t destination_end = 16u + shift + bits;
                        std::vector<uint8_t> actual((destination_end + 7u) / 8u + 2u, 0x96);
                        auto expected = actual;
                        const auto want = Reference(expected.data(), destination_end,
                            source.data(), source_end, count, requested, bpe);
                        const auto got = axiom::detail::CopyPackedRouteRunsBackward(
                            actual.data(), destination_end, source.data(), source_end,
                            count, requested, layout);
                        Require(actual == expected && got.entries == want.entries &&
                                got.runends == want.runends && got.examined <= count,
                                "disjoint backwards copy differs");
                        ++cases;
                    }
                    for (size_t gap : {size_t{0}, size_t{1}, size_t{7}, size_t{8},
                                       size_t{bpe}, size_t{65}}) {
                        const size_t from = 16u + source_end;
                        const size_t to = from + gap;
                        std::vector<uint8_t> initial((to + 7u) / 8u + 2u, 0x69);
                        for (size_t bit = 0; bit < bits; ++bit)
                            Write(initial.data(), from - bits + bit,
                                  Read(source.data(), offset + bit, 1), 1);
                        auto actual = initial;
                        auto expected = initial;
                        const auto want = Reference(expected.data(), to, initial.data(),
                            from, count, requested, bpe);
                        const auto got = axiom::detail::CopyPackedRouteRunsBackward(
                            actual.data(), to, actual.data(), from, count, requested, layout);
                        Require(actual == expected && got.entries == want.entries &&
                                got.runends == want.runends && got.examined <= count,
                                "right-overlapping backwards copy differs");
                        ++cases;
                    }
                }
            }
        }
    }
    for (unsigned bpe : {0u, 1u, 64u, 65u, UINT32_MAX}) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        const auto empty = axiom::detail::CopyPackedRouteRunsBackward(
            nullptr, 0, nullptr, 0, 0, 1, layout);
        const auto none = axiom::detail::CopyPackedRouteRunsBackward(
            nullptr, 0, nullptr, 0, 1, 0, layout);
        Require(empty.entries == 0 && none.entries == 0, "empty copy touched storage");
        if (!layout.supported()) {
            const auto wide = axiom::detail::CopyPackedRouteRunsBackward(
                nullptr, 0, nullptr, 0, 1, 1, layout);
            Require(wide.entries == 0, "unsupported copy touched storage");
        }
    }
    return cases;
}

struct NewEntry { uint32_t slot; uint64_t word; bool selected; };

size_t CheckMerges() {
    std::mt19937_64 random(0x911ac8);
    size_t cases = 0;
    for (unsigned bpe = 1; bpe <= 64; ++bpe) {
        const uint64_t field_mask = bpe == 64 ? UINT64_MAX : (UINT64_C(1) << bpe) - 1u;
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        for (uint32_t slots : {8u, 64u, 128u, 1024u}) {
            for (unsigned pattern = 0; pattern < 32; ++pattern) {
                std::vector<std::vector<uint64_t>> runs(slots);
                uint32_t old_count = 0;
                for (uint32_t slot = 0; slot < slots; ++slot) {
                    const unsigned count = pattern == 0 ? 0 :
                        pattern == 1 ? 1 : pattern == 2 ? (slot == slots / 2 ? 73 : 0) :
                        (random() % 7 == 0 ? static_cast<unsigned>(random() % 13) : 0);
                    for (unsigned i = 0; i < count; ++i)
                        runs[slot].push_back((random() & field_mask) & ~UINT64_C(1));
                    old_count += count;
                }
                std::vector<NewEntry> newcomers;
                // Leading/trailing unselected rows, duplicates, selected gaps,
                // first/last slots, empty slots, and all-selected/all-filtered.
                for (uint32_t slot = 0; slot < slots; ++slot) {
                    const unsigned count = pattern == 3 ? (slot + 1 == slots ? 9 : 0) :
                        pattern == 4 ? (slot == 0 ? 9 : 0) :
                        (random() % 5 == 0 ? static_cast<unsigned>(random() % 7) : 0);
                    for (unsigned i = 0; i < count; ++i) {
                        const uint64_t word = i % 3 == 0 && !newcomers.empty()
                            ? newcomers.back().word : random() & field_mask;
                        newcomers.push_back({slot, word,
                            pattern == 5 ? false : pattern == 6 ? true : (random() % 3 != 0)});
                    }
                }
                uint32_t inserts = 0;
                for (const auto& item : newcomers) inserts += item.selected;
                const uint32_t new_count = old_count + inserts;
                std::vector<uint8_t> bitmap((slots + 7u) / 8u + 2u, 0);
                bitmap.front() = 0x5a; bitmap.back() = 0xa5;
                std::vector<uint8_t> initial((size_t{new_count} * bpe + 7u) / 8u + 2u, 0x69);
                uint32_t entry = 0;
                for (uint32_t slot = 0; slot < slots; ++slot) {
                    if (!runs[slot].empty()) Write(bitmap.data() + 1, slot, 1, 1);
                    for (size_t i = 0; i < runs[slot].size(); ++i)
                        Write(initial.data() + 1, size_t{entry++} * bpe,
                              runs[slot][i] | (i + 1 == runs[slot].size()), bpe);
                }
                auto expected = initial;
                auto expected_bitmap = bitmap;
                for (const auto& item : newcomers) {
                    if (!item.selected) continue;
                    runs[item.slot].insert(runs[item.slot].begin(), item.word & ~UINT64_C(1));
                    Write(expected_bitmap.data() + 1, item.slot, 1, 1);
                }
                entry = 0;
                for (const auto& run : runs)
                    for (size_t i = 0; i < run.size(); ++i)
                        Write(expected.data() + 1, size_t{entry++} * bpe,
                              run[i] | (i + 1 == run.size()), bpe);
                auto actual = initial;
                const auto got = axiom::detail::PrependPackedRoutesInPlace(
                    actual.data() + 1, bitmap.data() + 1, slots, old_count, new_count,
                    0, newcomers.size(), layout,
                    [&](size_t i) { return newcomers[i].slot; },
                    [&](size_t i) { return newcomers[i].word; },
                    [&](size_t i) { return newcomers[i].selected; });
                if (!got.complete || got.inserted != inserts ||
                    got.resident_entries_moved > old_count || actual != expected ||
                    bitmap != expected_bitmap) {
                    std::cerr << "bpe=" << bpe << " slots=" << slots << " pattern=" << pattern
                              << " old=" << old_count << " insert=" << inserts << '\n';
                    throw std::runtime_error("in-place merge differs from immutable-source oracle");
                }
                ++cases;
            }
        }
    }
    return cases;
}

void CheckGuards() {
    const long page_result = ::sysconf(_SC_PAGESIZE);
    Require(page_result > 0, "no page size");
    const size_t page = static_cast<size_t>(page_result);
    auto* base = static_cast<uint8_t*>(::mmap(nullptr, page * 6,
        PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    Require(base != MAP_FAILED, "guard mmap failed");
    Require(::mprotect(base + page, page, PROT_READ | PROT_WRITE) == 0 &&
            ::mprotect(base + 4 * page, page, PROT_READ | PROT_WRITE) == 0,
            "guard protection failed");
    for (unsigned bpe = 1; bpe <= 64; ++bpe) {
        for (size_t shift = 0; shift < 8; ++shift) {
            constexpr uint32_t count = 17;
            const size_t end = shift + size_t{count} * bpe;
            const size_t bytes = (end + 7u) / 8u;
            for (bool left : {false, true}) {
                uint8_t* source = base + (left ? page : 2u * page - bytes);
                uint8_t* destination = base + (left ? 4u * page : 5u * page - bytes);
                std::memset(source, 0x55, bytes);
                std::memset(destination, 0x96, bytes);
                for (uint32_t i = 0; i < count; ++i)
                    Write(source, shift + size_t{i} * bpe, i + 1u == count, 1);
                std::vector<uint8_t> original(source, source + bytes);
                std::vector<uint8_t> expected(destination, destination + bytes);
                const auto want = Reference(expected.data(), end, original.data(),
                    end, count, 1, bpe);
                const auto got = axiom::detail::CopyPackedRouteRunsBackward(
                    destination, end, source, end, count, 1,
                    axiom::detail::PackedRouteRunCopyLayout(bpe));
                Require(got.entries == want.entries && got.runends == want.runends &&
                        std::memcmp(destination, expected.data(), bytes) == 0,
                        "guarded copy differs");
            }
        }
    }
    Require(::mprotect(base + page, page, PROT_READ) == 0, "readonly protection failed");
    const auto identity = axiom::detail::CopyPackedRouteRunsBackward(
        base + page, 7u + 17u * 64u, base + page, 7u + 17u * 64u, 17, 1,
        axiom::detail::PackedRouteRunCopyLayout(64));
    Require(identity.entries == 17 && identity.runends == 1, "readonly identical span differs");
    Require(::munmap(base, page * 6) == 0, "guard munmap failed");
}

}  // namespace

int main() {
    try {
        const auto copies = CheckCopies();
        const auto merges = CheckMerges();
        CheckGuards();
        std::cout << "packed reverse insertion: " << copies << " copy cases, "
                  << merges << " exact merge cases; guarded/readonly spans passed\n";
    } catch (const std::exception& error) {
        std::cerr << "packed reverse insertion failed: " << error.what() << '\n';
        return 1;
    }
}
