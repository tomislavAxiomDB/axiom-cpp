#include "byte_key_order.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <vector>

#include <sys/mman.h>
#include <unistd.h>

// Only the helper invocation is inside this scope. All fixture/reference
// allocations happen outside it. Cover scalar, array, aligned and nothrow new;
// the pointer-sized snapshot must not gain a second item-sized C++ allocation.
namespace {
thread_local bool count_allocations = false;
thread_local size_t allocation_count = 0;

void* Allocate(size_t bytes, size_t alignment = 0) {
    if (count_allocations) ++allocation_count;
    void* result = nullptr;
    if (alignment) {
        if (posix_memalign(&result, alignment, std::max(bytes, size_t{1})) != 0)
            result = nullptr;
    } else {
        result = std::malloc(std::max(bytes, size_t{1}));
    }
    if (!result) throw std::bad_alloc();
    return result;
}
}  // namespace

void* operator new(size_t n) { return Allocate(n); }
void* operator new[](size_t n) { return Allocate(n); }
void* operator new(size_t n, std::align_val_t a) {
    return Allocate(n, static_cast<size_t>(a));
}
void* operator new[](size_t n, std::align_val_t a) {
    return Allocate(n, static_cast<size_t>(a));
}
void* operator new(size_t n, const std::nothrow_t&) noexcept {
    try { return Allocate(n); } catch (...) { return nullptr; }
}
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
    try { return Allocate(n); } catch (...) { return nullptr; }
}
void* operator new(size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    try { return Allocate(n, static_cast<size_t>(a)); } catch (...) { return nullptr; }
}
void* operator new[](size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    try { return Allocate(n, static_cast<size_t>(a)); } catch (...) { return nullptr; }
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept {
    std::free(p);
}

namespace {
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #condition); \
    std::abort(); \
} } while (false)

struct View {
    const uint8_t* data;
    size_t len;
};

int Sign(int value) { return (value > 0) - (value < 0); }

int ReferenceCompare(View a, View b) {
    const size_t common = std::min(a.len, b.len);
    const int order = common ? std::memcmp(a.data, b.data, common) : 0;
    return order ? Sign(order) : (a.len > b.len) - (a.len < b.len);
}

uint64_t ReferencePrefix(View key) {
    uint64_t result = 0;
    for (size_t i = 0; i < 8; ++i)
        result = (result << 8) | (i < key.len ? key.data[i] : 0);
    return result;
}

size_t comparison_cases = 0;
void CheckCompare(View a, View b) {
    const uint64_t pa = axiom::detail::KeyPrefix8(a.data, a.len);
    const uint64_t pb = axiom::detail::KeyPrefix8(b.data, b.len);
    CHECK(pa == ReferencePrefix(a));
    CHECK(pb == ReferencePrefix(b));
    const int expected = ReferenceCompare(a, b);
    CHECK(Sign(axiom::detail::CompareKeyBytes(a.data, a.len, b.data, b.len)) == expected);
    CHECK(Sign(axiom::detail::CompareKeyBytesAfterPrefix(
        pa, a.data, a.len, pb, b.data, b.len)) == expected);
    CHECK(Sign(axiom::detail::CompareKeyBytesAfterPrefix(
        pb, b.data, b.len, pa, a.data, a.len)) == -expected);
    const bool lex_less = (a.len && b.len)
        ? std::lexicographical_compare(a.data, a.data + a.len,
                                       b.data, b.data + b.len)
        : a.len < b.len;
    CHECK(lex_less == (expected < 0));
    ++comparison_cases;
}

View Bytes(const std::vector<uint8_t>& key) { return {key.data(), key.size()}; }

void CheckComparisons() {
    CheckCompare({nullptr, 0}, {nullptr, 0});
    std::mt19937_64 random(0xd3c4b5a6918270ULL);
    std::vector<std::vector<uint8_t>> keys;
    for (const size_t length : {0u, 1u, 2u, 3u, 4u, 7u, 8u, 9u, 15u, 16u,
                               17u, 31u, 32u, 63u, 64u, 65u, 255u, 256u,
                               257u, 4095u, 4096u, 4097u, 65535u, 65536u}) {
        for (uint8_t fill : {uint8_t{0}, uint8_t{0x7f}, uint8_t{0x80}, uint8_t{0xff}})
            keys.emplace_back(length, fill);
        std::vector<uint8_t> key(length);
        for (auto& byte : key) byte = static_cast<uint8_t>(random());
        keys.push_back(std::move(key));
    }
    for (size_t i = 0; i < 600; ++i) {
        std::vector<uint8_t> key(random() % 2049);
        for (auto& byte : key) byte = static_cast<uint8_t>(random());
        keys.push_back(std::move(key));
    }
    for (const auto& a : keys)
        for (const auto& b : keys) CheckCompare(Bytes(a), Bytes(b));

    // Exercise every significant byte of the prefix, including unsigned high
    // bytes. For the long keys, the first mismatch may be far beyond byte 8.
    for (const size_t length : {8u, 9u, 32u, 4096u, 65536u}) {
        std::vector<uint8_t> a(length, 0x83), b = a;
        for (const size_t position : {size_t{0}, size_t{1}, size_t{2}, size_t{3},
                size_t{4}, size_t{5}, size_t{6}, size_t{7}, length / 2, length - 1}) {
            for (unsigned byte = 0; byte < 256; ++byte) {
                b[position] = static_cast<uint8_t>(byte);
                CheckCompare(Bytes(a), Bytes(b));
                b[position] = a[position];
            }
        }
    }
    // Different lengths can have equal zero-padded prefixes. Neither equal
    // prefixes nor eight equal bytes imply equal keys.
    for (size_t prefix_length = 0; prefix_length <= 8; ++prefix_length) {
        std::vector<uint8_t> a(prefix_length, 0x91);
        for (size_t extra = 0; extra < 24; ++extra) {
            auto b = a;
            b.resize(prefix_length + extra, 0);
            CheckCompare(Bytes(a), Bytes(b));
            if (extra) {
                b.back() = 0xff;
                CheckCompare(Bytes(a), Bytes(b));
            }
        }
    }
}

void CheckGuardPages() {
    const long page_size = sysconf(_SC_PAGESIZE);
    CHECK(page_size > 512);
    const size_t page = static_cast<size_t>(page_size);
    auto* mapping = static_cast<uint8_t*>(mmap(nullptr, page * 3, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(mapping != MAP_FAILED);
    CHECK(mprotect(mapping + page, page, PROT_READ | PROT_WRITE) == 0);
    uint8_t* const begin = mapping + page;
    uint8_t* const end = begin + page;
    for (size_t length = 0; length <= 512; ++length) {
        // The last valid byte directly precedes PROT_NONE. Length zero gives
        // an inaccessible non-null address which must never be dereferenced.
        uint8_t* key = end - length;
        for (size_t i = 0; i < length; ++i) key[i] = static_cast<uint8_t>(i * 71 + length);
        std::vector<uint8_t> copy(length);
        if (length) std::memcpy(copy.data(), key, length);
        CheckCompare({key, length}, Bytes(copy));
        CheckCompare({key, length}, {nullptr, 0});
        if (length) {
            copy.back() ^= 0x80;
            CheckCompare({key, length}, Bytes(copy));
        }
    }
    // Sort pointer-sized views whose valid key ends all touch the guard. This
    // exercises the radix byte classifier as well as its comparison fallback.
    std::vector<View> guarded_keys(513);
    std::vector<const View*> actual(guarded_keys.size()), expected;
    for (size_t i = 0; i < 512; ++i) end[-1 - static_cast<ptrdiff_t>(i)] =
        static_cast<uint8_t>(i * 31);
    for (size_t i = 0; i < guarded_keys.size(); ++i) {
        guarded_keys[i] = {end - i, i};
        actual[i] = &guarded_keys[i];
    }
    std::mt19937_64 random(0x6217abULL);
    std::shuffle(actual.begin(), actual.end(), random);
    expected = actual;
    std::sort(expected.begin(), expected.end(), [](const View* a, const View* b) {
        return ReferenceCompare(*a, *b) < 0;
    });
    allocation_count = 0;
    count_allocations = true;
    axiom::detail::SortByteKeyRecords(actual.begin(), actual.end(),
                                      [](const View* key) { return *key; });
    count_allocations = false;
    CHECK(allocation_count == 0);
    CHECK(actual == expected);  // Distinct lengths make all these keys distinct.
    // Also cover every start alignment adjacent to the leading guard page.
    for (size_t offset = 0; offset < 64; ++offset) {
        uint8_t* key = begin + offset;
        for (size_t i = 0; i < 129; ++i) key[i] = static_cast<uint8_t>(offset + i * 17);
        for (size_t length = 0; length <= 129; ++length) {
            std::vector<uint8_t> copy(key, key + length);
            CheckCompare({key, length}, Bytes(copy));
        }
    }
    CHECK(munmap(mapping, page * 3) == 0);
}

struct Record {
    std::vector<uint8_t> key;
    size_t id;
};
struct PointerRecord { const Record* record; };
static_assert(sizeof(PointerRecord) == sizeof(void*), "No per-item prefix storage");

void CheckSort(size_t count, unsigned pattern) {
    std::mt19937_64 random(0xc71f53e2ULL + count * 11 + pattern);
    std::vector<Record> records(count);
    for (size_t i = 0; i < count; ++i) {
        auto& record = records[i];
        record.id = i;
        size_t length = 8;
        if (pattern == 1) length = 72 + random() % 17;
        if (pattern == 5) length = random() % 32;
        if (pattern == 6) length = random() % 17;
        if (pattern == 7) length = 64;
        record.key.resize(length);
        for (auto& byte : record.key) byte = static_cast<uint8_t>(random());
        if (pattern == 1) std::fill_n(record.key.begin(), 64, 0xfe);
        if (pattern == 2) {
            std::fill(record.key.begin(), record.key.end(), 0);
            record.key.back() = static_cast<uint8_t>(i % 11);
        }
        if (pattern == 6) std::fill(record.key.begin(), record.key.end(), 0);
        if (pattern == 7) std::fill(record.key.begin(), record.key.end(), 0x81);
    }
    Record guard_before{{0xff}, count}, guard_after{{0}, count + 1};
    std::vector<PointerRecord> actual(count + 2), expected(count);
    actual.front() = {&guard_before};
    actual.back() = {&guard_after};
    for (size_t i = 0; i < count; ++i) actual[i + 1] = expected[i] = {&records[i]};
    const auto reference_less = [](const PointerRecord& a, const PointerRecord& b) {
        return ReferenceCompare(Bytes(a.record->key), Bytes(b.record->key)) < 0;
    };
    std::sort(expected.begin(), expected.end(), reference_less);
    if (pattern == 3 || pattern == 4) {
        std::copy(expected.begin(), expected.end(), actual.begin() + 1);
        if (pattern == 4) std::reverse(actual.begin() + 1, actual.end() - 1);
    }
    allocation_count = 0;
    count_allocations = true;
    axiom::detail::SortByteKeyRecords(actual.begin() + 1, actual.end() - 1,
        [](const PointerRecord& record) { return Bytes(record.record->key); });
    count_allocations = false;
    CHECK(allocation_count == 0);
    CHECK(actual.front().record == &guard_before);
    CHECK(actual.back().record == &guard_after);
    std::vector<uint8_t> seen(count, 0);
    for (size_t i = 0; i < count; ++i) {
        const Record* record = actual[i + 1].record;
        CHECK(record->id < count);
        CHECK(record == &records[record->id]);
        CHECK(seen[record->id]++ == 0);
        CHECK(ReferenceCompare(Bytes(record->key), Bytes(expected[i].record->key)) == 0);
        if (i) CHECK(!reference_less(actual[i + 1], actual[i]));
    }
    for (const auto present : seen) CHECK(present == 1);
}
}  // namespace

int main() {
    CheckComparisons();
    CheckGuardPages();
    size_t sort_cases = 0;
    for (const size_t count : {0u, 1u, 2u, 3u, 31u, 63u, 64u, 65u, 127u,
             128u, 129u, 255u, 256u, 257u, 511u, 512u, 513u, 1024u, 4096u,
             16384u, 65536u, 65537u}) {
        for (unsigned pattern = 0; pattern < 8; ++pattern) {
            CheckSort(count, pattern);
            ++sort_cases;
        }
    }
    std::printf("byte key order: %zu differential pairs, %zu pointer sorts; "
                "guard pages and zero-allocation helper checks passed\n",
                comparison_cases, sort_cases);
}
