#include "packed_route_bits.h"

#include <cstdlib>
#include <iostream>
#include <numeric>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace {
bool CheckRunEndSelection() {
    // Independent bit-by-bit masks and oracle: dense, sparse and absent
    // continuations, changing word phase, exact/partial tails and underruns.
    for (uint32_t bpe = 1; bpe <= 73; ++bpe) {
        std::vector<uint64_t> masks(bpe / std::gcd(bpe, 64u));
        for (size_t word = 0; word < masks.size(); ++word)
            for (unsigned bit = 0; bit < 64; ++bit)
                if ((word * 64 + bit) % bpe == 0)
                    masks[word] |= UINT64_C(1) << bit;
        for (uint32_t count : {0u, 1u, 2u, 9u, 63u, 64u, 65u, 129u, 257u}) {
            for (unsigned pattern = 0; pattern < 3; ++pattern) {
                // Padding deliberately contains ones. Selection must stop at
                // the valid bit extent rather than discover a padded runend.
                std::vector<uint8_t> data((size_t{count} * bpe + 7) / 8, 0xff);
                uint32_t total = 0;
                for (uint32_t entry = 0; entry < count; ++entry) {
                    const bool end = pattern == 0 ||
                        (pattern == 1 && (entry % 7 == 0 || entry + 1 == count));
                    const size_t bit = size_t{entry} * bpe;
                    const auto mask = static_cast<uint8_t>(1u << (bit % 8));
                    if (!end) data[bit / 8] &= static_cast<uint8_t>(~mask);
                    total += end;
                }
                for (uint32_t wanted = 0; wanted <= total + 1; ++wanted) {
                    uint32_t seen = 0, expected = 0;
                    while (expected < count && seen < wanted) {
                        const size_t bit = size_t{expected++} * bpe;
                        seen += (data[bit / 8] >> (bit % 8)) & 1u;
                    }
                    const auto actual = axiom::detail::FindPackedRouteRunEnd(
                        data.data(), count, bpe, wanted, masks.data(), masks.size());
                    if (actual != expected) {
                        std::cerr << "runend selection mismatch bpe=" << bpe
                                  << " count=" << count << " wanted=" << wanted << '\n';
                        return false;
                    }
                }
            }
        }
    }
    // A partial final machine word ends at an inaccessible page boundary.
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) return false;
    auto* memory = static_cast<uint8_t*>(::mmap(nullptr, 2 * page,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (memory == MAP_FAILED) return false;
    if (::mprotect(memory + page, page, PROT_NONE) != 0) return false;
    for (uint32_t bpe = 1; bpe <= 73; ++bpe) {
        std::vector<uint64_t> masks(bpe / std::gcd(bpe, 64u));
        for (size_t word = 0; word < masks.size(); ++word)
            for (unsigned bit = 0; bit < 64; ++bit)
                if ((word * 64 + bit) % bpe == 0)
                    masks[word] |= UINT64_C(1) << bit;
        constexpr uint32_t count = 9;
        const size_t bytes = (size_t{count} * bpe + 7) / 8;
        auto* data = memory + page - bytes;
        std::memset(data, 0xff, bytes);
        for (uint32_t wanted = 0; wanted <= count + 1; ++wanted)
            if (axiom::detail::FindPackedRouteRunEnd(
                    data, count, bpe, wanted, masks.data(), masks.size()) !=
                std::min(wanted, count)) return false;
    }
    if (::munmap(memory, 2 * page) != 0) return false;
    return axiom::detail::FindPackedRouteRunEnd(nullptr, 0, 0, 1, nullptr, 0) == 0 &&
           axiom::detail::FindPackedRouteRunEnd(nullptr, 1, 0, 0, nullptr, 0) == 0;
}
} // namespace

int main() {
    if (!CheckRunEndSelection()) return 1;
    uint64_t random = UINT64_C(0x91fc54a8b26713de);
    // Prefix caching must preserve (prefix, original index) order exactly,
    // including duplicate prefixes, zero/one-entry runs, and the comparator
    // fallback when both fields cannot fit the existing uint32_t workspace.
    for (unsigned prefix_bits : {0u, 1u, 2u, 10u, 12u, 24u, 31u, 32u, 64u}) {
        const uint64_t prefix_mask = prefix_bits == 64 ? UINT64_MAX
            : (UINT64_C(1) << prefix_bits) - 1u;
        for (uint32_t count : {0u, 1u, 2u, 3u, 7u, 16u, 65u, 257u, 4097u}) {
            std::vector<uint64_t> prefixes(count);
            for (uint32_t i = 0; i < count; ++i) {
                random ^= random << 13;
                random ^= random >> 7;
                random ^= random << 17;
                prefixes[i] = (i % 3 == 0 ? 0 : random) & prefix_mask;
            }
            std::vector<uint32_t> expected(count);
            std::iota(expected.begin(), expected.end(), 0u);
            std::sort(expected.begin(), expected.end(), [&](uint32_t a, uint32_t b) {
                return prefixes[a] == prefixes[b] ? a < b : prefixes[a] < prefixes[b];
            });
            constexpr uint32_t sentinel = UINT32_C(0xeaceb00c);
            std::vector<uint32_t> actual(count + 2u, sentinel);
            size_t decodes = 0;
            const auto order = axiom::detail::SortPackedRouteRunIndices(
                actual.data() + 1, count, prefix_bits, [&](uint32_t i) {
                    ++decodes;
                    return prefixes.at(i);
                });
            if (actual.front() != sentinel || actual.back() != sentinel ||
                (order.encoded && decodes != count)) {
                std::cerr << "run order workspace/decode bound mismatch\n";
                return 1;
            }
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t index = order.Index(actual[i + 1]);
                if (index != expected[i] ||
                    (order.encoded &&
                     (actual[i + 1] >> order.index_bits) != prefixes[index])) {
                    std::cerr << "run order mismatch bits=" << prefix_bits
                              << " count=" << count << " index=" << i << '\n';
                    return 1;
                }
            }
        }
    }
    // Empty work may supply no storage and must neither call the decoder nor
    // perform pointer arithmetic on the null order buffer.
    axiom::detail::SortPackedRouteRunIndices(nullptr, 0, 1, [](uint32_t) {
        std::abort();
        return uint64_t{0};
    });
    for (size_t offset = 0; offset < 24; ++offset) {
        for (unsigned width = 0; width <= 64; ++width) {
            for (unsigned iteration = 0; iteration < 256; ++iteration) {
                random ^= random << 13;
                random ^= random >> 7;
                random ^= random << 17;
                const size_t bytes = (offset + width + 7) / 8;
                std::vector<uint8_t> actual(bytes, static_cast<uint8_t>(random >> 32));
                auto word_actual = actual;
                auto expected = actual;
                for (unsigned bit = 0; bit < width; ++bit) {
                    const size_t at = offset + bit;
                    const auto mask = static_cast<uint8_t>(1u << (at & 7u));
                    expected[at >> 3u] = static_cast<uint8_t>(
                        (expected[at >> 3u] & ~mask) |
                        (((random >> bit) & 1u) != 0 ? mask : 0));
                }
                axiom::detail::StorePackedRouteBits(actual.data(), offset, random, width);
                axiom::detail::StorePackedRouteWord(word_actual.data(), offset, random, width);
                const uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1u;
                if (actual != expected || word_actual != expected ||
                    axiom::detail::LoadPackedRouteBits(actual.data(), offset, width) != (random & mask) ||
                    axiom::detail::LoadPackedRouteWord(word_actual.data(), offset, width) != (random & mask)) {
                    std::cerr << "packed field mismatch offset=" << offset << " width=" << width << '\n';
                    return 1;
                }
            }
        }
    }
    auto span_reference = [](std::vector<uint8_t>& dst, size_t dst_bit,
                              const std::vector<uint8_t>& src, size_t src_bit,
                              uint32_t available, uint32_t requested, uint32_t bpe) {
        axiom::detail::PackedRouteRunSpan span;
        while (span.entries < available && span.runends < requested) {
            const size_t bit = src_bit + static_cast<size_t>(span.entries) * bpe;
            span.runends += (src[bit >> 3u] >> (bit & 7u)) & 1u;
            ++span.entries;
        }
        for (size_t bit = 0; bit < static_cast<size_t>(span.entries) * bpe; ++bit) {
            const size_t from = src_bit + bit, to = dst_bit + bit;
            const uint8_t mask = static_cast<uint8_t>(1u << (to & 7u));
            dst[to >> 3u] = static_cast<uint8_t>((dst[to >> 3u] & ~mask) |
                (((src[from >> 3u] >> (from & 7u)) & 1u) != 0 ? mask : 0));
        }
        return span;
    };
    // Every compact BPE and byte offset: partial words, dense/sparse runends,
    // several requested runends per call, valid tails, and explicit underruns.
    // Source vectors have exactly their valid byte extent (ASan checks reads).
    for (uint32_t bpe = 1; bpe <= 64; ++bpe) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        for (size_t src_shift = 0; src_shift < 8; ++src_shift) {
            for (uint32_t count : {0u, 1u, 9u, 65u}) {
                std::vector<uint8_t> source((src_shift + size_t{count} * bpe + 7u) / 8u);
                for (auto& byte : source) {
                    random ^= random << 13;
                    random ^= random >> 7;
                    random ^= random << 17;
                    byte = static_cast<uint8_t>(random);
                }
                uint32_t total_runs = 0;
                for (uint32_t entry = 0; entry < count; ++entry) {
                    const size_t bit = src_shift + size_t{entry} * bpe;
                    const uint8_t mask = static_cast<uint8_t>(1u << (bit & 7u));
                    const bool end = entry + 1u == count ||
                        entry % (1u + (bpe + src_shift) % 11u) == 0;
                    source[bit >> 3u] = static_cast<uint8_t>(
                        (source[bit >> 3u] & ~mask) | (end ? mask : 0));
                    total_runs += end;
                }
                for (uint32_t requested : {0u, 1u, 2u, 3u, total_runs, total_runs + 1u}) {
                    for (size_t dst_shift = 0; dst_shift < 8; ++dst_shift) {
                        const size_t dst_bit = 16u + dst_shift;
                        std::vector<uint8_t> actual(
                            (dst_bit + size_t{count} * bpe + 7u) / 8u + 2u, 0xa6);
                        auto expected = actual;
                        const auto want = span_reference(expected, dst_bit, source,
                            src_shift, count, requested, bpe);
                        const auto got = axiom::detail::CopyPackedRouteRuns(
                            actual.data(), dst_bit, source.data(), src_shift,
                            count, requested, layout);
                        if (actual != expected || got.entries != want.entries ||
                            got.runends != want.runends) {
                            std::cerr << "run span mismatch bpe=" << bpe
                                      << " source-offset=" << src_shift
                                      << " destination-offset=" << dst_shift
                                      << " count=" << count << " runs=" << requested << '\n';
                            return 1;
                        }
                    }
                    // Move an overlapping span left by less than a byte,
                    // exactly a byte, and a full entry; gap0 must not write.
                    for (size_t gap : {size_t{0}, size_t{1}, size_t{7}, size_t{8}, size_t{bpe}}) {
                        const size_t from = 16u + src_shift + gap;
                        const size_t to = from - gap;
                        std::vector<uint8_t> initial(
                            (from + size_t{count} * bpe + 7u) / 8u + 2u, 0x59);
                        for (size_t bit = 0; bit < size_t{count} * bpe; ++bit) {
                            const size_t at = from + bit;
                            const uint8_t mask = static_cast<uint8_t>(1u << (at & 7u));
                            const size_t original = src_shift + bit;
                            initial[at >> 3u] = static_cast<uint8_t>((initial[at >> 3u] & ~mask) |
                                (((source[original >> 3u] >> (original & 7u)) & 1u) ? mask : 0));
                        }
                        auto actual = initial;
                        auto expected = initial;
                        const auto want = span_reference(expected, to, initial,
                            from, count, requested, bpe);
                        const auto got = axiom::detail::CopyPackedRouteRuns(
                            actual.data(), to, actual.data(), from, count, requested, layout);
                        if (actual != expected || got.entries != want.entries ||
                            got.runends != want.runends) {
                            std::cerr << "overlapping run span mismatch bpe=" << bpe
                                      << " offset=" << src_shift << " gap=" << gap
                                      << " count=" << count << " runs=" << requested << '\n';
                            return 1;
                        }
                    }
                }
            }
        }
    }
    // Empty/unsupported requests touch no storage, including null buffers.
    for (uint32_t bpe : {0u, 1u, 64u, 65u, 73u, UINT32_MAX}) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        const auto empty = axiom::detail::CopyPackedRouteRuns(
            nullptr, 0, nullptr, 0, 0, 1, layout);
        const auto none = axiom::detail::CopyPackedRouteRuns(
            nullptr, 0, nullptr, 0, 1, 0, layout);
        if (empty.entries != 0 || empty.runends != 0 || none.entries != 0 || none.runends != 0)
            return 1;
        if (!layout.supported()) {
            const auto wide = axiom::detail::CopyPackedRouteRuns(
                nullptr, 0, nullptr, 0, 1, 1, layout);
            if (wide.entries != 0 || wide.runends != 0) return 1;
        }
    }
    // Protect the byte immediately after BOTH valid extents. In particular an
    // unaligned64-bit field may touch its ninth byte, but never a tenth byte.
    const long page_result = ::sysconf(_SC_PAGESIZE);
    if (page_result <= 0) return 1;
    const size_t page = static_cast<size_t>(page_result);
    auto* guarded = static_cast<uint8_t*>(::mmap(nullptr, 4u * page,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (guarded == MAP_FAILED) return 1;
    if (::mprotect(guarded + page, page, PROT_NONE) != 0 ||
        ::mprotect(guarded + 3u * page, page, PROT_NONE) != 0) return 1;
    for (uint32_t bpe = 1; bpe <= 64; ++bpe) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        for (size_t shift = 0; shift < 8; ++shift) {
            constexpr uint32_t count = 9;
            const size_t bytes = (shift + size_t{count} * bpe + 7u) / 8u;
            auto* source = guarded + page - bytes;
            auto* destination = guarded + 3u * page - bytes;
            std::memset(source, 0x65, bytes);
            std::memset(destination, 0xa6, bytes);
            for (uint32_t entry = 0; entry < count; ++entry)
                axiom::detail::StorePackedRouteBits(source,
                    shift + size_t{entry} * bpe, entry + 1u == count, 1);
            std::vector<uint8_t> original(source, source + bytes);
            std::vector<uint8_t> expected(destination, destination + bytes);
            const auto want = span_reference(expected, shift, original, shift, count, 1, bpe);
            const auto got = axiom::detail::CopyPackedRouteRuns(
                destination, shift, source, shift, count, 1, layout);
            if (got.entries != want.entries || got.runends != want.runends ||
                std::memcmp(destination, expected.data(), bytes) != 0) return 1;
        }
    }
    // Identical-span counting must also work on read-only storage; writing
    // the same value back would violate this fast-path contract.
    if (::mprotect(guarded, page, PROT_READ) != 0) return 1;
    auto* identical = guarded + page - ((7u + 9u * 64u + 7u) / 8u);
    const auto identity = axiom::detail::CopyPackedRouteRuns(
        identical, 7, identical, 7, 9, 1,
        axiom::detail::PackedRouteRunCopyLayout(64));
    if (identity.entries != 9 || identity.runends != 1) return 1;
    if (::munmap(guarded, 4u * page) != 0) return 1;
    // Compare the complete migration transformation with the original
    // bit-at-a-time definition, including drained widths and >64-bit entries.
    auto reference_store = [](std::vector<uint8_t>& out, size_t at,
                              uint64_t value, unsigned width) {
        for (unsigned bit = 0; bit < width; ++bit) {
            const uint8_t mask = static_cast<uint8_t>(1u << ((at + bit) & 7u));
            out[(at + bit) >> 3u] = static_cast<uint8_t>(
                (out[(at + bit) >> 3u] & ~mask) |
                (((value >> bit) & 1u) != 0 ? mask : 0));
        }
    };
    for (unsigned old_la : {1u, 5u, 6u, 7u, 13u, 31u, 55u, 56u}) {
        for (unsigned new_la : {1u, 5u, 6u, 8u, 14u, 32u, 55u, 56u}) {
            for (unsigned old_vb : {0u, 1u, 4u, 8u, 16u}) {
                for (unsigned new_vb : {old_vb, std::min(16u, old_vb + 1u)}) {
                    constexpr uint32_t count = 137;
                    const unsigned old_bpe = 1 + old_la + old_vb;
                    const unsigned new_bpe = 1 + new_la + new_vb;
                    std::vector<uint8_t> widths(size_t{1} << old_vb);
                    for (size_t value = 0; value < widths.size(); ++value)
                        widths[value] = static_cast<uint8_t>(value % (old_la + 1));
                    std::vector<uint8_t> source((count * old_bpe + 7) / 8, 0);
                    std::vector<uint8_t> expected((count * new_bpe + 7) / 8, 0);
                    for (uint32_t i = 0; i < count; ++i) {
                        random ^= random << 13;
                        random ^= random >> 7;
                        random ^= random << 17;
                        const uint64_t value = random & (widths.size() - 1);
                        const unsigned width = widths[value];
                        const uint64_t la = random & ((UINT64_C(1) << width) - 1u);
                        const uint64_t adjusted = width > new_la ? la >> (width - new_la) : la;
                        reference_store(source, size_t{i} * old_bpe, i % 3 == 0, 1);
                        reference_store(source, size_t{i} * old_bpe + 1, la, old_la);
                        reference_store(source, size_t{i} * old_bpe + 1 + old_la, value, old_vb);
                        reference_store(expected, size_t{i} * new_bpe, i % 3 == 0, 1);
                        reference_store(expected, size_t{i} * new_bpe + 1, adjusted, new_la);
                        reference_store(expected, size_t{i} * new_bpe + 1 + new_la, value, new_vb);
                    }
                    std::vector<uint8_t> actual(expected.size(), 0);
                    axiom::detail::RepackRouteEntryWidths(source.data(), actual.data(), count,
                        old_la, new_la, old_vb, new_vb, widths.data());
                    if (actual != expected) {
                        std::cerr << "width conversion mismatch la=" << old_la << "->" << new_la
                                  << " vb=" << old_vb << "->" << new_vb << '\n';
                        return 1;
                    }
                }
            }
        }
    }
    std::cout << "packed fields, single-pass run spans, run ordering, and width migrations preserve format and exact valid prefixes\n";
}
