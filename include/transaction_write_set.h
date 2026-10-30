#pragma once

#include "record_format.h"
#include <algorithm>
#include <cstring>
#include <functional>
#include <numeric>
#include <optional>
#include <string_view>
#include <vector>

namespace axiom {

// Caller-owned private writes. Offsets, never pointers, survive buffer growth
// and savepoint copies. Exact byte comparison resolves hash collisions. There
// is no shared allocator/pool or synchronization in this representation.
class TransactionWriteSet {
public:
    struct Value { RecordType type; std::string_view bytes; };
    struct View { std::string_view first; Value second; };

    std::optional<Value> Find(std::string_view key) const {
        const auto id = Locate(key, Hash(key));
        if (id == missing) return std::nullopt;
        return At(id).second;
    }
    bool Contains(std::string_view key) const { return Locate(key, Hash(key)) != missing; }
    size_t Size() const { return entries_.size(); }
    size_t LiveBytes() const { return live_bytes_; }
    size_t StoredBytes() const { return bytes_.size(); }
    size_t ByteCapacity() const { return bytes_.capacity(); }
    View At(size_t id) const {
        const auto& entry = entries_[id];
        return {Bytes(entry.key, entry.key_size), {entry.type, Bytes(entry.value, entry.value_size)}};
    }
    // Ordered traversal is needed at commit/iterator capture, not on each
    // point insertion. Materialize numeric offsets once per changed key set.
    const std::vector<size_t>& Ordered() const {
        if (ordered_valid_) return ordered_;
        std::vector<size_t> order(entries_.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return At(a).first < At(b).first;
        });
        ordered_.swap(order); ordered_valid_ = true;
        return ordered_;
    }
    void Clear() { *this = TransactionWriteSet{}; }

    // Allocation failure leaves all logical writes unchanged. Space from
    // replaced values is reclaimed once dead bytes exceed live bytes; a long
    // transaction repeatedly updating one key cannot retain its history.
    void Set(std::string_view key, RecordType type, std::string_view value) {
        const auto hash = Hash(key);
        const auto id = Locate(key, hash);
        const bool fresh = id == missing;
        const auto old_size = fresh ? 0 : entries_[id].value_size;
        const auto live = Add(live_bytes_ - old_size, Add(fresh ? key.size() : 0, value.size()));
        const bool fits = !fresh && value.size() <= old_size;
        const auto required = fits ? bytes_.size() :
            Add(bytes_.size(), Add(fresh ? key.size() : 0, value.size()));
        if (fresh) {
            EnsureIndex(Add(entries_.size(), 1));
            Reserve(entries_, Add(entries_.size(), 1));
        }
        if ((required > live && required - live > live) ||
            (required > bytes_.capacity() && (Borrows(key) || Borrows(value)))) {
            Repack(id, key, hash, type, value, live);
            return;
        }
        Reserve(bytes_, required);
        if (fits) {
            if (!value.empty()) std::memmove(bytes_.data() + entries_[id].value, value.data(), value.size());
            entries_[id].value_size = value.size(); entries_[id].type = type;
        } else {
            const auto offset = bytes_.size(); bytes_.resize(required);
            if (fresh) {
                Copy(bytes_, offset, key); Copy(bytes_, offset + key.size(), value);
                entries_.push_back({offset, key.size(), offset + key.size(), value.size(), hash, type});
                Index(entries_.size() - 1, index_); ordered_valid_ = false;
            } else {
                Copy(bytes_, offset, value);
                entries_[id].value = offset; entries_[id].value_size = value.size(); entries_[id].type = type;
            }
        }
        live_bytes_ = live;
    }
private:
    struct Entry {
        size_t key, key_size, value, value_size, hash;
        RecordType type;
    };
    static constexpr size_t missing = SIZE_MAX;
    static size_t Hash(std::string_view key) { return std::hash<std::string_view>{}(key); }
    static size_t Add(size_t a, size_t b) {
        if (b > SIZE_MAX - a) throw std::bad_alloc();
        return a + b;
    }
    template<class T> static void Reserve(std::vector<T>& buffer, size_t size) {
        if (size > buffer.max_size()) throw std::bad_alloc();
        if (size <= buffer.capacity()) return;
        const auto grown = buffer.capacity() <= buffer.max_size() / 2 ? buffer.capacity() * 2 : buffer.max_size();
        buffer.reserve(std::max(size, grown));
    }
    static void Copy(std::vector<char>& into, size_t offset, std::string_view value) {
        if (!value.empty()) std::memmove(into.data() + offset, value.data(), value.size());
    }
    std::string_view Bytes(size_t offset, size_t size) const {
        return size ? std::string_view(bytes_.data() + offset, size) : std::string_view{};
    }
    bool Borrows(std::string_view value) const {
        if (value.empty() || bytes_.empty()) return false;
        const auto pointer = reinterpret_cast<uintptr_t>(value.data());
        const auto begin = reinterpret_cast<uintptr_t>(bytes_.data());
        return pointer >= begin && pointer - begin < bytes_.size();
    }
    size_t Locate(std::string_view key, size_t hash) const {
        if (index_.empty()) return missing;
        auto slot = hash & (index_.size() - 1);
        while (const auto item = index_[slot]) {
            const auto& entry = entries_[item - 1];
            if (entry.hash == hash && Bytes(entry.key, entry.key_size) == key) return item - 1;
            slot = (slot + 1) & (index_.size() - 1);
        }
        return missing;
    }
    void Index(size_t id, std::vector<size_t>& index) const {
        auto slot = entries_[id].hash & (index.size() - 1);
        while (index[slot]) slot = (slot + 1) & (index.size() - 1);
        index[slot] = id + 1;
    }
    void EnsureIndex(size_t count) {
        if (count <= index_.size() / 2) return;
        size_t size = std::max(size_t{1}, index_.size());
        while (count > size / 2) {
            if (size > index_.max_size() / 2) throw std::bad_alloc();
            size *= 2;
        }
        std::vector<size_t> index(size);
        for (size_t id = 0; id < entries_.size(); ++id) Index(id, index);
        index_.swap(index);
    }
    void Repack(size_t id, std::string_view key, size_t hash, RecordType type,
                std::string_view value, size_t live) {
        std::vector<char> bytes(live);
        auto entries = entries_;
        if (id == missing) entries.reserve(Add(entries.size(), 1));
        size_t offset = 0;
        for (size_t i = 0; i < entries.size(); ++i) {
            auto& entry = entries[i];
            const auto old = At(i);
            const auto payload = i == id ? value : old.second.bytes;
            Copy(bytes, offset, old.first); entry.key = offset; offset += old.first.size();
            Copy(bytes, offset, payload); entry.value = offset; entry.value_size = payload.size(); offset += payload.size();
            if (i == id) entry.type = type;
        }
        if (id == missing) {
            Copy(bytes, offset, key); Copy(bytes, offset + key.size(), value);
            entries.push_back({offset, key.size(), offset + key.size(), value.size(), hash, type});
        }
        bytes_.swap(bytes); entries_.swap(entries); live_bytes_ = live;
        if (id == missing) { Index(entries_.size() - 1, index_); ordered_valid_ = false; }
    }
    std::vector<char> bytes_;
    std::vector<Entry> entries_;
    std::vector<size_t> index_;
    mutable std::vector<size_t> ordered_;
    size_t live_bytes_ = 0;
    mutable bool ordered_valid_ = true;
};
} // namespace axiom
