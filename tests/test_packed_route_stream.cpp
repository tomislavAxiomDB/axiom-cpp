#include "packed_route_stream.h"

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

struct TrackStores {
    uint8_t* begin;
    std::vector<unsigned>* writes;

    void Write(uint8_t* out, uint64_t word, unsigned bytes) {
        const size_t offset = static_cast<size_t>(out - begin);
        Require(offset <= writes->size() && bytes <= writes->size() - offset,
                "store outside the exact occupied output bytes");
        for (unsigned i = 0; i < bytes; ++i)
            Require((*writes)[offset + i]++ == 0, "output byte rewritten");
        axiom::detail::PackedRouteStreamStore::Write(out, word, bytes);
    }
};

void CheckComplete(const std::vector<uint8_t>& actual,
                   const std::vector<uint8_t>& expected,
                   const std::vector<unsigned>& writes) {
    Require(actual == expected, "packed stream differs from bit-by-bit oracle");
    for (unsigned count : writes) Require(count == 1, "output byte never written");
}

size_t CheckFields() {
    std::mt19937_64 random(0xb732c10);
    size_t cases = 0;
    for (unsigned width = 1; width <= 64; ++width) {
        for (unsigned prefix = 0; prefix < 64; ++prefix) {
            for (unsigned count : {0u, 1u, 2u, 3u, 7u, 8u, 9u, 31u, 65u}) {
                const size_t bits = prefix + size_t{count} * width;
                const size_t bytes = (bits + 7u) / 8u;
                std::vector<uint8_t> actual(bytes + 2u, 0x96);
                auto expected = actual;
                std::memset(expected.data() + 1, 0, bytes);
                std::vector<unsigned> writes(bytes, 0);
                axiom::detail::PackedRouteStreamWriter<TrackStores> out(
                    actual.data() + 1, {actual.data() + 1, &writes});
                const uint64_t prefix_value = random();
                out.Append(prefix_value, prefix);
                Write(expected.data() + 1, 0, prefix_value, prefix);
                for (unsigned i = 0; i < count; ++i) {
                    const uint64_t value = random(); // Dirty bits above width.
                    out.Append(value, width);
                    Write(expected.data() + 1, prefix + size_t{i} * width, value, width);
                    out.Append(UINT64_MAX, 0);
                }
                out.Finish();
                out.Finish(); // Empty finish cannot write again.
                CheckComplete(actual, expected, writes);
                ++cases;
            }
        }
    }
    // Variable field sizes straddle every pending-bit boundary, including64.
    for (unsigned trial = 0; trial < 1024; ++trial) {
        std::vector<unsigned> widths(128);
        size_t bits = 0;
        for (auto& width : widths) { width = random() % 65u; bits += width; }
        const size_t bytes = (bits + 7u) / 8u;
        std::vector<uint8_t> actual(bytes + 2u, 0x69);
        auto expected = actual;
        std::memset(expected.data() + 1, 0, bytes);
        std::vector<unsigned> writes(bytes, 0);
        axiom::detail::PackedRouteStreamWriter<TrackStores> out(
            actual.data() + 1, {actual.data() + 1, &writes});
        size_t bit = 0;
        for (unsigned width : widths) {
            const uint64_t word = random();
            out.Append(word, width);
            Write(expected.data() + 1, bit, word, width);
            bit += width;
        }
        out.Finish();
        CheckComplete(actual, expected, writes);
        ++cases;
    }
    return cases;
}

axiom::detail::PackedRouteRunSpan ReferenceSpan(
    const uint8_t* source, size_t offset, uint32_t count,
    uint32_t requested, unsigned bpe) {
    axiom::detail::PackedRouteRunSpan span;
    while (span.entries < count && span.runends < requested) {
        span.runends += Read(source, offset + size_t{span.entries} * bpe, 1);
        ++span.entries;
    }
    return span;
}

size_t CheckCopies() {
    std::mt19937_64 random(0xa82bc10);
    size_t cases = 0;
    for (unsigned bpe = 1; bpe <= 64; ++bpe) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        for (size_t source_offset = 0; source_offset < 8; ++source_offset) {
            for (uint32_t count : {0u, 1u, 7u, 31u, 65u}) {
                const size_t source_bits = size_t{count} * bpe;
                std::vector<uint8_t> source((source_offset + source_bits + 7u) / 8u);
                for (auto& byte : source) byte = static_cast<uint8_t>(random());
                uint32_t runends = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    const bool end = i + 1u == count || i % (1u + bpe % 13u) == 0;
                    Write(source.data(), source_offset + size_t{i} * bpe, end, 1);
                    runends += end;
                }
                const auto immutable_source = source;
                for (uint32_t requested : {0u, 1u, 2u, runends, runends + 1u}) {
                    const auto want = ReferenceSpan(
                        source.data(), source_offset, count, requested, bpe);
                    for (unsigned prefix : {0u, 1u, 7u, 8u, 31u, 63u}) {
                        // Append the remainder as a known-extent suffix. This
                        // verifies continuity between run copy, fields and tail.
                        const size_t bits = prefix + source_bits + 17u;
                        const size_t bytes = (bits + 7u) / 8u;
                        std::vector<uint8_t> actual(bytes + 2u, 0x96);
                        auto expected = actual;
                        std::memset(expected.data() + 1, 0, bytes);
                        std::vector<unsigned> writes(bytes, 0);
                        axiom::detail::PackedRouteStreamWriter<TrackStores> out(
                            actual.data() + 1, {actual.data() + 1, &writes});
                        const uint64_t prefix_value = random(), suffix_value = random();
                        out.Append(prefix_value, prefix);
                        const auto got = axiom::detail::CopyPackedRouteRunsToStream(
                            out, source.data(), source_offset, count, requested, layout);
                        Require(got.entries == want.entries && got.runends == want.runends,
                                "stream run boundary/count differs");
                        const size_t copied_bits = size_t{got.entries} * bpe;
                        axiom::detail::AppendPackedRouteBits(out, source.data(),
                            source_offset + copied_bits, source_bits - copied_bits);
                        out.Append(suffix_value, 17);
                        out.Finish();
                        Write(expected.data() + 1, 0, prefix_value, prefix);
                        for (size_t bit = 0; bit < source_bits; ++bit)
                            Write(expected.data() + 1, prefix + bit,
                                  Read(source.data(), source_offset + bit, 1), 1);
                        Write(expected.data() + 1, prefix + source_bits, suffix_value, 17);
                        CheckComplete(actual, expected, writes);
                        Require(source == immutable_source, "stream modified immutable source");
                        ++cases;
                    }
                }
            }
        }
    }
    axiom::detail::PackedRouteStreamWriter<> empty(nullptr);
    empty.Append(UINT64_MAX, 0);
    empty.Finish();
    axiom::detail::AppendPackedRouteBits(empty, nullptr, 0, 0);
    for (unsigned bpe : {0u, 1u, 64u, 65u, UINT32_MAX}) {
        const axiom::detail::PackedRouteRunCopyLayout layout(bpe);
        Require(axiom::detail::CopyPackedRouteRunsToStream(
            empty, nullptr, 0, 0, 1, layout).entries == 0, "empty source accessed");
        Require(axiom::detail::CopyPackedRouteRunsToStream(
            empty, nullptr, 0, 1, 0, layout).entries == 0, "empty request accessed");
        if (!layout.supported()) Require(axiom::detail::CopyPackedRouteRunsToStream(
            empty, nullptr, 0, 1, 1, layout).entries == 0, "wide source accessed");
    }
    empty.Finish();
    return cases;
}

size_t CheckGuards() {
    const long page_result = ::sysconf(_SC_PAGESIZE);
    Require(page_result > 0, "no page size");
    const size_t page = static_cast<size_t>(page_result);
    auto* base = static_cast<uint8_t*>(::mmap(nullptr, page * 6,
        PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    Require(base != MAP_FAILED, "guard mmap failed");
    Require(::mprotect(base + 4 * page, page, PROT_READ | PROT_WRITE) == 0,
            "destination guard protection failed");
    size_t cases = 0;
    for (unsigned bpe = 1; bpe <= 64; ++bpe) {
        for (size_t shift = 0; shift < 8; ++shift) {
            constexpr uint32_t count = 17;
            const size_t source_bits = size_t{count} * bpe;
            const size_t source_bytes = (shift + source_bits + 7u) / 8u;
            const unsigned prefix = (bpe + shift) % 64u;
            const size_t bytes = (prefix + source_bits + 7u) / 8u;
            for (bool left : {false, true}) {
                Require(::mprotect(base + page, page, PROT_READ | PROT_WRITE) == 0,
                        "source writable protection failed");
                uint8_t* source = base + (left ? page : 2u * page - source_bytes);
                uint8_t* destination = base + (left ? 4u * page : 5u * page - bytes);
                std::memset(source, 0x55, source_bytes);
                std::memset(destination, 0x96, bytes);
                for (uint32_t i = 0; i < count; ++i)
                    Write(source, shift + size_t{i} * bpe, i + 1u == count, 1);
                Require(::mprotect(base + page, page, PROT_READ) == 0,
                        "source readonly protection failed");
                std::vector<uint8_t> expected(bytes, 0);
                Write(expected.data(), 0, UINT64_MAX, prefix);
                for (size_t bit = 0; bit < source_bits; ++bit)
                    Write(expected.data(), prefix + bit, Read(source, shift + bit, 1), 1);
                axiom::detail::PackedRouteStreamWriter<> out(destination);
                out.Append(UINT64_MAX, prefix);
                const auto got = axiom::detail::CopyPackedRouteRunsToStream(
                    out, source, shift, count, 1,
                    axiom::detail::PackedRouteRunCopyLayout(bpe));
                out.Finish();
                Require(got.entries == count && got.runends == 1 &&
                        std::memcmp(destination, expected.data(), bytes) == 0,
                        "guarded stream differs");
                ++cases;
            }
        }
    }
    Require(::munmap(base, page * 6) == 0, "guard munmap failed");
    return cases;
}

}  // namespace

int main() {
    try {
        const auto fields = CheckFields();
        const auto copies = CheckCopies();
        const auto guards = CheckGuards();
        std::cout << "packed stream: " << fields << " field sequences, "
                  << copies << " run/tail cases, " << guards
                  << " guarded readonly-source cases; every occupied byte stored once\n";
    } catch (const std::exception& error) {
        std::cerr << "packed stream failed: " << error.what() << '\n';
        return 1;
    }
}
