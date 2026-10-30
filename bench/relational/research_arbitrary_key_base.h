#pragma once

// Standalone exact key dictionary. All identity comes from the supplied bytes;
// no numeric-domain oracle, fingerprints, or external key-to-ID mapping exists.
// Strings are binary, including empty keys, embedded NULs and prefix keys.
// This immutable representation provides no database durability/concurrency.
// Caller-owned lookup scratch and Cursor scratch are explicitly chargeable.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace exactkeys {

struct Memory {
    std::size_t requested = 0, usable = 0;
    Memory& operator+=(Memory other) {
        requested += other.requested; usable += other.usable; return *this;
    }
};
template<class T> inline Memory VectorMemory(const std::vector<T>& values) {
    Memory m{values.capacity() * sizeof(T), values.capacity() * sizeof(T)};
#if defined(__GLIBC__)
    if (values.capacity()) m.usable = malloc_usable_size(
        const_cast<void*>(static_cast<const void*>(values.data())));
#endif
    return m;
}

enum class Encoding { FrontCoded, Uint64Delta, Plain };

class Base {
public:
    class Cursor {
    public:
        Cursor() = default;
        bool next(std::string_view& key);
        Memory memory() const {
            Memory m{sizeof(*this), sizeof(*this)}; m += VectorMemory(scratch_); return m;
        }
    private:
        friend class Base;
        explicit Cursor(const Base* base);
        const Base* base_ = nullptr;
        std::size_t ordinal_ = 0, block_ = 0, offset_ = 0, length_ = 0;
        std::uint32_t local_ = 0;
        std::uint64_t integer_value_ = 0;
        std::vector<char> scratch_;
        std::array<char, 8> integer_bytes_{};
    };

    Base() = default;
    Base(const std::vector<std::string>& sorted_unique, std::size_t restart_every,
         std::size_t max_key_bytes, Encoding encoding)
        : encoding_(encoding), restart_every_(restart_every),
          max_key_bytes_(max_key_bytes), count_(sorted_unique.size()) {
        // 4096 is the explicit prototype key-size contract, not a tuning value.
        if (!restart_every || restart_every > std::numeric_limits<std::uint32_t>::max() ||
            !max_key_bytes || max_key_bytes > 4096)
            throw std::invalid_argument("invalid dictionary restart/key-size configuration");
        if (encoding != Encoding::FrontCoded && encoding != Encoding::Uint64Delta &&
            encoding != Encoding::Plain)
            throw std::invalid_argument("unknown dictionary encoding");
        for (std::size_t i = 0; i < sorted_unique.size(); ++i) {
            const auto& key = sorted_unique[i];
            if (key.size() > max_key_bytes ||
                (encoding == Encoding::Uint64Delta && key.size() != 8))
                throw std::invalid_argument("key exceeds dictionary contract");
            if (i && Compare(sorted_unique[i - 1], key) >= 0)
                throw std::invalid_argument("dictionary input must be sorted and unique");
        }
        // Two encoding passes reserve exact output capacities; no input keys
        // are retained. Construction time includes this size-discovery pass.
        if (encoding == Encoding::FrontCoded) {
            const auto sizes = EncodeFront(sorted_unique, false);
            data_.reserve(sizes.bytes); blocks_.reserve(sizes.blocks);
            EncodeFront(sorted_unique, true);
        } else if (encoding == Encoding::Uint64Delta) {
            const auto sizes = EncodeIntegers(sorted_unique, false);
            data_.reserve(sizes.bytes); blocks_.reserve(sizes.blocks);
            EncodeIntegers(sorted_unique, true);
        } else {
            std::size_t bytes = 0;
            fixed_width_ = true;
            fixed_length_ = sorted_unique.empty() ? 0 : sorted_unique.front().size();
            for (const auto& key : sorted_unique) {
                bytes = CheckedAdd(bytes, key.size());
                fixed_width_ = fixed_width_ && key.size() == fixed_length_;
            }
            if (count_ == std::numeric_limits<std::size_t>::max())
                throw std::length_error("dictionary offset count overflow");
            data_.reserve(bytes);
            if (!fixed_width_) { offsets_.reserve(count_ + 1); offsets_.push_back(0); }
            for (const auto& key : sorted_unique) {
                AppendBytes(key);
                if (!fixed_width_) offsets_.push_back(data_.size());
            }
        }
    }

    Base(const Base&) = delete;
    Base& operator=(const Base&) = delete;
    Base(Base&&) = default;
    Base& operator=(Base&&) = default;

    std::size_t size() const noexcept { return count_; }
    std::size_t max_key_bytes() const noexcept { return max_key_bytes_; }
    std::size_t restart_every() const noexcept { return restart_every_; }
    Encoding encoding() const noexcept { return encoding_; }
    std::size_t block_count() const noexcept { return blocks_.size(); }
    std::size_t encoded_bytes() const noexcept { return data_.size(); }
    Cursor cursor() const { return Cursor(this); }

    bool contains(std::string_view key) const {
        std::size_t rank; return find(key, rank);
    }
    bool contains(std::string_view key, std::vector<char>& scratch) const {
        std::size_t rank; return find(key, rank, scratch);
    }
    bool find(std::string_view key, std::size_t& rank) const {
        std::vector<char> scratch;
        return find(key, rank, scratch);
    }
    // Reusable scratch belongs to the caller. This Base stays immutable and
    // simultaneous readers can provide independent workspaces safely.
    bool find(std::string_view key, std::size_t& rank, std::vector<char>& scratch) const {
        if (!count_ || key.size() > max_key_bytes_) return false;
        if (encoding_ == Encoding::Plain) {
            std::size_t lo = 0, hi = count_;
            while (lo < hi) {
                const auto mid = lo + (hi - lo) / 2;
                const int cmp = Compare(PlainKey(mid), key);
                if (cmp < 0) lo = mid + 1; else hi = mid;
            }
            if (lo < count_ && Compare(PlainKey(lo), key) == 0) { rank = lo; return true; }
            return false;
        }
        if (encoding_ == Encoding::Uint64Delta) return FindInteger(key, rank);
        std::size_t lo = 0, hi = blocks_.size();
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (Compare(FrontFirst(blocks_[mid]), key) <= 0) lo = mid + 1;
            else hi = mid;
        }
        if (!lo) return false;
        const auto& block = blocks_[lo - 1];
        if (scratch.size() < max_key_bytes_) scratch.resize(max_key_bytes_);
        const auto* p = data_.data() + block.offset;
        for (std::uint32_t i = 0; i < block.count; ++i) {
            const auto prefix = static_cast<std::size_t>(ReadVar(p));
            const auto suffix = static_cast<std::size_t>(ReadVar(p));
            if (suffix) std::memcpy(scratch.data() + prefix, p, suffix);
            p += suffix;
            const int cmp = Compare(std::string_view(scratch.data(), prefix + suffix), key);
            if (!cmp) { rank = static_cast<std::size_t>(block.rank) + i; return true; }
            if (cmp > 0) return false;
        }
        return false;
    }

    Memory memory() const {
        Memory m{sizeof(*this), sizeof(*this)};
        m += VectorMemory(data_); m += VectorMemory(blocks_); m += VectorMemory(offsets_);
        return m;
    }
    // Size discovery borrows input string views. Every owned vector is reserved
    // exactly once before filling, and construction has no heap scratch or
    // old/new reallocation overlap. The final owned footprint is its build peak;
    // the caller separately charges the input strings and enclosing workspaces.
    Memory build_peak() const { return memory(); }

private:
    enum class IntegerMode : std::uint8_t { Delta, Raw };
    struct Block {
        std::uint64_t offset = 0, first = 0, rank = 0;
        std::uint32_t count = 0;
        IntegerMode mode = IntegerMode::Delta;
    };
    struct Sizes { std::size_t bytes = 0, blocks = 0; };

    static int Compare(std::string_view a, std::string_view b) noexcept {
        const auto length = std::min(a.size(), b.size());
        const int cmp = length ? std::memcmp(a.data(), b.data(), length) : 0;
        if (cmp) return cmp;
        return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
    }
    static std::size_t Common(std::string_view a, std::string_view b) noexcept {
        const auto length = std::min(a.size(), b.size());
        std::size_t i = 0; while (i < length && a[i] == b[i]) ++i; return i;
    }
    static std::size_t CheckedAdd(std::size_t a, std::size_t b) {
        if (b > std::numeric_limits<std::size_t>::max() - a)
            throw std::length_error("dictionary byte count overflow");
        return a + b;
    }
    static std::size_t VarSize(std::uint64_t value) noexcept {
        std::size_t n = 1; while (value >= 128) { value >>= 7; ++n; } return n;
    }
    void AppendVar(std::uint64_t value) {
        while (value >= 128) { data_.push_back(static_cast<std::uint8_t>(value) | 128); value >>= 7; }
        data_.push_back(static_cast<std::uint8_t>(value));
    }
    static std::uint64_t ReadVar(const std::uint8_t*& p) noexcept {
        std::uint64_t value = 0; unsigned shift = 0;
        for (;;) {
            const auto byte = *p++; value |= std::uint64_t{byte & 127U} << shift;
            if (!(byte & 128)) return value;
            shift += 7;
        }
    }
    static std::uint64_t ReadBigEndian(const char* p) noexcept {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i) value = (value << 8) | static_cast<unsigned char>(p[i]);
        return value;
    }
    static void WriteBigEndian(std::uint64_t value, char* p) noexcept {
        for (unsigned i = 0; i < 8; ++i) { p[7 - i] = static_cast<char>(value & 255); value >>= 8; }
    }
    void AppendBytes(std::string_view bytes) {
        if (!bytes.empty()) data_.insert(data_.end(), bytes.begin(), bytes.end());
    }
    std::string_view DataView(std::size_t offset, std::size_t length) const noexcept {
        return std::string_view(data_.empty() ? "" : reinterpret_cast<const char*>(data_.data()) + offset,
                                length);
    }
    std::string_view PlainKey(std::size_t ordinal) const noexcept {
        if (fixed_width_) return DataView(ordinal * fixed_length_, fixed_length_);
        const auto start = static_cast<std::size_t>(offsets_[ordinal]);
        return DataView(start, static_cast<std::size_t>(offsets_[ordinal + 1]) - start);
    }
    std::string_view FrontFirst(const Block& block) const noexcept {
        const auto* p = data_.data() + block.offset;
        ReadVar(p); // Restart prefix is always zero.
        const auto size = static_cast<std::size_t>(ReadVar(p));
        return std::string_view(reinterpret_cast<const char*>(p), size);
    }

    Sizes EncodeFront(const std::vector<std::string>& keys, bool write) {
        Sizes sizes;
        std::size_t block_bytes = 0, block_records = 0;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const auto& key = keys[i];
            std::size_t prefix = block_records ? Common(keys[i - 1], key) : 0;
            std::size_t suffix = key.size() - prefix;
            std::size_t record_bytes = VarSize(prefix) + VarSize(suffix) + suffix;
            bool restart = !block_records || block_records == restart_every_ ||
                           CheckedAdd(block_bytes, record_bytes) > max_key_bytes_;
            if (restart) {
                prefix = 0; suffix = key.size();
                record_bytes = VarSize(prefix) + VarSize(suffix) + suffix;
                ++sizes.blocks; block_records = 0; block_bytes = 0;
                if (write) blocks_.push_back(Block{data_.size(), 0, i, 0, IntegerMode::Delta});
            }
            // A single maximum-sized key may exceed the payload budget by its
            // two length varints. It still forms one valid restart block.
            sizes.bytes = CheckedAdd(sizes.bytes, record_bytes);
            block_bytes = CheckedAdd(block_bytes, record_bytes); ++block_records;
            if (write) {
                AppendVar(prefix); AppendVar(suffix); AppendBytes(std::string_view(key).substr(prefix));
                ++blocks_.back().count;
            }
        }
        return sizes;
    }

    Sizes EncodeIntegers(const std::vector<std::string>& keys, bool write) {
        Sizes sizes;
        for (std::size_t begin = 0; begin < keys.size();) {
            const auto count = std::min(restart_every_, keys.size() - begin);
            const auto first = ReadBigEndian(keys[begin].data());
            std::uint64_t previous = first;
            std::size_t delta_bytes = 0;
            for (std::size_t i = 1; i < count; ++i) {
                const auto value = ReadBigEndian(keys[begin + i].data());
                delta_bytes = CheckedAdd(delta_bytes, VarSize(value - previous)); previous = value;
            }
            const auto raw_bytes = (count - 1) * 8;
            const bool delta = delta_bytes < raw_bytes;
            sizes.bytes = CheckedAdd(sizes.bytes, delta ? delta_bytes : raw_bytes); ++sizes.blocks;
            if (write) {
                blocks_.push_back(Block{data_.size(), first, begin, static_cast<std::uint32_t>(count),
                                       delta ? IntegerMode::Delta : IntegerMode::Raw});
                previous = first;
                for (std::size_t i = 1; i < count; ++i) {
                    const auto& key = keys[begin + i];
                    const auto value = ReadBigEndian(key.data());
                    if (delta) AppendVar(value - previous); else AppendBytes(key);
                    previous = value;
                }
            }
            begin += count;
        }
        return sizes;
    }

    bool FindInteger(std::string_view key, std::size_t& rank) const noexcept {
        if (key.size() != 8) return false;
        const auto value = ReadBigEndian(key.data());
        std::size_t lo = 0, hi = blocks_.size();
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (blocks_[mid].first <= value) lo = mid + 1; else hi = mid;
        }
        if (!lo) return false;
        const auto& block = blocks_[lo - 1];
        if (block.first == value) { rank = static_cast<std::size_t>(block.rank); return true; }
        if (block.mode == IntegerMode::Raw) {
            std::size_t begin = 1, end = block.count;
            while (begin < end) {
                const auto mid = begin + (end - begin) / 2;
                const auto candidate = ReadBigEndian(reinterpret_cast<const char*>(data_.data()) +
                    block.offset + (mid - 1) * 8);
                if (candidate < value) begin = mid + 1; else end = mid;
            }
            if (begin < block.count && ReadBigEndian(reinterpret_cast<const char*>(data_.data()) +
                block.offset + (begin - 1) * 8) == value) {
                rank = static_cast<std::size_t>(block.rank) + begin; return true;
            }
            return false;
        }
        const auto* p = data_.data() + block.offset;
        auto candidate = block.first;
        for (std::uint32_t i = 1; i < block.count; ++i) {
            candidate += ReadVar(p);
            if (candidate == value) { rank = static_cast<std::size_t>(block.rank) + i; return true; }
            if (candidate > value) return false;
        }
        return false;
    }

    Encoding encoding_ = Encoding::FrontCoded;
    std::size_t restart_every_ = 0, max_key_bytes_ = 0, count_ = 0;
    std::size_t fixed_length_ = 0;
    bool fixed_width_ = false;
    std::vector<std::uint8_t> data_;
    std::vector<Block> blocks_;
    std::vector<std::uint64_t> offsets_;
};

inline Base::Cursor::Cursor(const Base* base) : base_(base) {
    if (base_->encoding_ == Encoding::FrontCoded && base_->count_)
        scratch_.resize(base_->max_key_bytes_);
}

inline bool Base::Cursor::next(std::string_view& key) {
    if (!base_ || ordinal_ >= base_->count_) return false;
    if (base_->encoding_ == Encoding::Plain) {
        key = base_->PlainKey(ordinal_++); return true;
    }
    const auto& block = base_->blocks_[block_];
    if (!local_) offset_ = static_cast<std::size_t>(block.offset);
    if (base_->encoding_ == Encoding::FrontCoded) {
        const auto* p = base_->data_.data() + offset_;
        const auto prefix = static_cast<std::size_t>(Base::ReadVar(p));
        const auto suffix = static_cast<std::size_t>(Base::ReadVar(p));
        if (suffix) std::memcpy(scratch_.data() + prefix, p, suffix);
        p += suffix; offset_ = static_cast<std::size_t>(p - base_->data_.data());
        length_ = prefix + suffix; key = std::string_view(scratch_.data(), length_);
    } else {
        if (!local_) integer_value_ = block.first;
        else if (block.mode == IntegerMode::Raw) {
            integer_value_ = Base::ReadBigEndian(reinterpret_cast<const char*>(base_->data_.data()) + offset_);
            offset_ += 8;
        } else {
            const auto* p = base_->data_.data() + offset_;
            integer_value_ += Base::ReadVar(p);
            offset_ = static_cast<std::size_t>(p - base_->data_.data());
        }
        Base::WriteBigEndian(integer_value_, integer_bytes_.data());
        key = std::string_view(integer_bytes_.data(), integer_bytes_.size());
    }
    ++ordinal_; ++local_;
    if (local_ == block.count) { ++block_; local_ = 0; }
    return true;
}

} // namespace exactkeys
