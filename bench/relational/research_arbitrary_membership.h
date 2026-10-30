#pragma once

// Standalone, serialized exact membership experiment. This is not an Axiom
// concurrency, transaction, persistence or recovery implementation. Resident
// key identity lives in compressed bases, including the mutable delta buckets.
// Full strings materialized during a bucket rewrite or merge are temporary and
// explicitly included in the reported workspace peaks.
#include "research_arbitrary_key_base.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace exactkeys {
namespace membership_detail {

inline Memory Add(Memory a, Memory b) { a += b; return a; }
inline Memory Difference(Memory a, Memory b) {
    return {a.requested - b.requested, a.usable - b.usable};
}
inline void Max(Memory& target, Memory value) {
    target.requested = std::max(target.requested, value.requested);
    target.usable = std::max(target.usable, value.usable);
}
template<class T> inline Memory VectorHeap(const std::vector<T>& values) {
    Memory m{values.capacity() * sizeof(T), values.capacity() * sizeof(T)};
#if defined(__GLIBC__)
    if (values.capacity()) m.usable = malloc_usable_size(
        const_cast<void*>(static_cast<const void*>(values.data())));
#endif
    return m;
}
inline Memory StringHeap(const std::string& value) {
    // libstdc++'s small-string buffer is part of the string object, which its
    // containing vector already accounts for. Heap strings include the NUL
    // terminator allocation even though NUL is not an identity delimiter.
    const auto begin = reinterpret_cast<std::uintptr_t>(&value);
    const auto data = reinterpret_cast<std::uintptr_t>(value.data());
    if ((data >= begin && data < begin + sizeof(value)) || !value.capacity())
        return {};
    Memory m{value.capacity() + 1, value.capacity() + 1};
#if defined(__GLIBC__)
    m.usable = malloc_usable_size(const_cast<char*>(value.data()));
#endif
    return m;
}
template<class T> inline Memory HeapObject(const T* value) {
    if (!value) return {};
    Memory m = value->memory();
#if defined(__GLIBC__)
    m.usable += malloc_usable_size(const_cast<T*>(value)) - sizeof(T);
#endif
    return m;
}
inline Memory BaseBuildPeak(const Base* base) {
    Memory result = base->build_peak();
#if defined(__GLIBC__)
    result.usable += malloc_usable_size(const_cast<Base*>(base)) - sizeof(Base);
#endif
    return result;
}
inline int Compare(std::string_view a, std::string_view b) {
    const auto common = std::min(a.size(), b.size());
    const int order = common ? std::memcmp(a.data(), b.data(), common) : 0;
    if (order) return order;
    return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
}
inline uint64_t Hash(std::string_view key) {
    uint64_t value = UINT64_C(14695981039346656037);
    for (unsigned char byte : key) {
        value ^= byte;
        value *= UINT64_C(1099511628211);
    }
    return value;
}

struct Change {
    std::string key;
    bool present;
};

class Delta {
    struct Bucket {
        std::unique_ptr<Base> keys;
        std::vector<uint8_t> states;
        std::vector<uint64_t> sequences;
        Memory memory() const {
            // Bucket itself is already counted in buckets_.capacity().
            return Add(HeapObject(keys.get()),
                       Add(VectorHeap(states), VectorHeap(sequences)));
        }
    };
    size_t limit_, restart_, max_key_, size_ = 0;
    std::vector<Bucket> buckets_;
    Memory owned_{}, last_set_peak_{};

    size_t bucket_for(std::string_view key) const {
        return static_cast<size_t>(Hash(key) % buckets_.size());
    }
public:
    Delta(size_t limit, size_t restart, size_t max_key)
        : limit_(limit), restart_(restart), max_key_(max_key) {
        if (!limit || !restart || !max_key)
            throw std::invalid_argument("delta capacities must be positive");
        const size_t count = limit / restart + (limit % restart != 0);
        buckets_.resize(count);
        owned_ = Add(Memory{sizeof(*this), sizeof(*this)}, VectorHeap(buckets_));
        last_set_peak_ = owned_;
    }
    Memory memory() const { return owned_; }
    Memory last_set_peak() const { return last_set_peak_; }
    size_t size() const { return size_; }

    bool find(std::string_view key, bool& state, uint64_t& sequence,
              std::vector<char>& scratch) const {
        if (!size_) return false;
        const auto& bucket = buckets_[bucket_for(key)];
        size_t rank = 0;
        if (!bucket.keys || !bucket.keys->find(key, rank, scratch)) return false;
        state = bucket.states[rank] != 0;
        sequence = bucket.sequences[rank];
        return true;
    }

    void set(std::string_view key, bool state, uint64_t sequence,
             std::vector<char>& scratch) {
        auto& old = buckets_[bucket_for(key)];
        size_t rank = 0;
        last_set_peak_ = owned_;
        if (old.keys && old.keys->find(key, rank, scratch)) {
            old.states[rank] = state;
            old.sequences[rank] = sequence;
            return;
        }
        if (size_ == limit_) throw std::length_error("explicit delta limit reached");
        const size_t count = old.states.size() + 1;
        std::vector<std::string> keys;
        keys.reserve(count);
        Memory key_heap{};
        Bucket replacement;
        replacement.states.reserve(count);
        replacement.sequences.reserve(count);
        const Memory local_objects{sizeof(keys) + sizeof(replacement),
                                   sizeof(keys) + sizeof(replacement)};
        auto temporary = [&] {
            return Add(local_objects,
                       Add(Add(VectorHeap(keys), key_heap), replacement.memory()));
        };
        Max(last_set_peak_, Add(owned_, temporary()));
        if (old.keys) {
            auto cursor = old.keys->cursor();
            std::string_view view;
            while (cursor.next(view)) {
                keys.emplace_back(view);
                key_heap += StringHeap(keys.back());
                Max(last_set_peak_, Add(Add(owned_, temporary()), cursor.memory()));
            }
        }
        const auto position = std::lower_bound(keys.begin(), keys.end(), key,
            [](const std::string& a, std::string_view b) { return Compare(a, b) < 0; });
        rank = static_cast<size_t>(position - keys.begin());
        // Reserve above guarantees insertion cannot allocate a second vector.
        auto inserted = keys.emplace(position, key);
        key_heap += StringHeap(*inserted);
        for (size_t i = 0; i < count; ++i) {
            if (i == rank) {
                replacement.states.push_back(state);
                replacement.sequences.push_back(sequence);
            } else {
                const size_t previous = i < rank ? i : i - 1;
                replacement.states.push_back(old.states[previous]);
                replacement.sequences.push_back(old.sequences[previous]);
            }
        }
        Max(last_set_peak_, Add(owned_, temporary()));
        replacement.keys = std::make_unique<Base>(keys, restart_, max_key_, Encoding::FrontCoded);
        const Memory finished_base = HeapObject(replacement.keys.get());
        Max(last_set_peak_, Add(Add(owned_, Difference(temporary(), finished_base)),
                              BaseBuildPeak(replacement.keys.get())));
        const Memory before = old.memory();
        const Memory after = replacement.memory();
        old = std::move(replacement);
        owned_ = Add(Difference(owned_, before), after);
        ++size_;
        Max(last_set_peak_, owned_);
    }

    // Materialization is a merge workspace, never retained in a resident delta.
    // The observer receives current temporary ownership, excluding this delta.
    template<class Observer>
    void append_changes(std::vector<Change>& changes, Memory& string_heap,
                        Observer observe) const {
        for (const auto& bucket : buckets_) {
            if (!bucket.keys) continue;
            auto cursor = bucket.keys->cursor();
            std::string_view key;
            size_t rank = 0;
            while (cursor.next(key)) {
                changes.push_back({std::string(key), bucket.states[rank++] != 0});
                string_heap += StringHeap(changes.back().key);
                observe(cursor.memory());
            }
        }
    }
};

} // namespace membership_detail

class Certificate {
    using Delta = membership_detail::Delta;
    size_t restart_, max_key_, overlay_limit_;
    Encoding encoding_;
    uint64_t source_ = 0, latest_ = 0, frozen_cut_ = 0, live_ = 0;
    std::unique_ptr<Base> base_;
    std::unique_ptr<Delta> active_, frozen_;
    // Serial reusable query workspace. Concurrent access requires independent
    // caller workspaces and publication ownership; neither is qualified here.
    mutable std::vector<char> scratch_;
    Memory owned_{}, update_peak_{}, merge_peak_{}, construction_peak_{};

    bool valid(std::string_view key) const {
        return key.size() <= max_key_ &&
               (encoding_ != Encoding::Uint64Delta || key.size() == sizeof(uint64_t));
    }
    void refresh_memory() {
        using namespace membership_detail;
        owned_ = Add(Memory{sizeof(*this), sizeof(*this)},
                     Add(VectorHeap(scratch_),
                         Add(HeapObject(base_.get()),
                             Add(HeapObject(active_.get()), HeapObject(frozen_.get())))));
    }
public:
    Certificate(const std::vector<std::string>& initial, size_t restart_every,
                size_t max_key_bytes, size_t overlay_limit, Encoding encoding)
        : restart_(restart_every), max_key_(max_key_bytes), overlay_limit_(overlay_limit),
          encoding_(encoding) {
        using namespace membership_detail;
        if (!restart_ || !max_key_ || !overlay_limit_)
            throw std::invalid_argument("certificate capacities must be positive");
        for (const auto& key : initial)
            if (!valid(key)) throw std::invalid_argument("unsupported key length");
        base_ = std::make_unique<Base>(initial, restart_, max_key_, encoding_);
        construction_peak_ = Add(Memory{sizeof(*this), sizeof(*this)}, BaseBuildPeak(base_.get()));
        active_ = std::make_unique<Delta>(overlay_limit_, restart_, max_key_);
        scratch_.resize(max_key_);
        live_ = initial.size();
        refresh_memory();
        Max(construction_peak_, owned_);
        update_peak_ = merge_peak_ = owned_;
    }
    Certificate(const Certificate&) = delete;
    Certificate& operator=(const Certificate&) = delete;
    bool contains(std::string_view key, uint64_t snapshot) const {
        if (!valid(key) || snapshot < source_) return false;
        bool state;
        uint64_t sequence;
        if (active_->find(key, state, sequence, scratch_))
            return sequence <= snapshot && state;
        if (frozen_ && frozen_->find(key, state, sequence, scratch_))
            return sequence <= snapshot && state;
        return base_->contains(key, scratch_);
    }
    bool current(std::string_view key) const {
        if (!valid(key)) return false;
        bool state;
        uint64_t sequence;
        if (active_->find(key, state, sequence, scratch_)) return state;
        if (frozen_ && frozen_->find(key, state, sequence, scratch_)) return state;
        return base_->contains(key, scratch_);
    }
    void set(std::string_view key, bool present, uint64_t sequence) {
        using namespace membership_detail;
        if (!valid(key)) throw std::invalid_argument("unsupported key length");
        if (sequence < latest_) throw std::invalid_argument("nonmonotone update sequence");
        const bool previous = current(key);
        const Memory old_active = HeapObject(active_.get());
        active_->set(key, present, sequence, scratch_);
        Memory delta_peak = active_->last_set_peak();
#if defined(__GLIBC__)
        delta_peak.usable += malloc_usable_size(active_.get()) - sizeof(Delta);
#endif
        Max(update_peak_, Add(Difference(owned_, old_active), delta_peak));
        owned_ = Add(Difference(owned_, old_active), HeapObject(active_.get()));
        if (previous != present) { if (present) ++live_; else --live_; }
        latest_ = sequence;
    }
    void freeze() {
        using namespace membership_detail;
        if (frozen_) throw std::logic_error("one frozen delta is permitted");
        auto fresh = std::make_unique<Delta>(overlay_limit_, restart_, max_key_);
        frozen_ = std::move(active_);
        active_ = std::move(fresh);
        frozen_cut_ = latest_;
        refresh_memory();
        merge_peak_ = Add(owned_, Memory{sizeof(fresh), sizeof(fresh)});
    }
    void merge(uint64_t new_source_sequence) {
        using namespace membership_detail;
        const uint64_t cut = frozen_ ? frozen_cut_ : latest_;
        if (new_source_sequence < source_ || new_source_sequence < cut ||
            new_source_sequence > latest_)
            throw std::invalid_argument("merge source must cover frozen updates");
        if (!frozen_) freeze();
        std::vector<Change> changes;
        changes.reserve(frozen_->size());
        std::vector<std::string> merged;
        Memory change_strings{}, merged_strings{};
        const Memory local_objects{sizeof(changes) + sizeof(merged),
                                   sizeof(changes) + sizeof(merged)};
        auto temporary = [&] {
            return Add(local_objects,
                       Add(Add(VectorHeap(changes), change_strings),
                           Add(VectorHeap(merged), merged_strings)));
        };
        auto observe = [&](Memory additional = {}) {
            Max(merge_peak_, Add(Add(owned_, temporary()), additional));
        };
        observe();
        frozen_->append_changes(changes, change_strings,
                                [&](Memory cursor) { observe(cursor); });
        std::sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
            return Compare(a.key, b.key) < 0;
        });
        if (changes.size() > std::numeric_limits<size_t>::max() - base_->size())
            throw std::length_error("merge key count overflow");
        // This conservative reservation and every decoded string count toward
        // peak memory. It is intentionally not presented as a streaming merge.
        merged.reserve(base_->size() + changes.size());
        observe();
        {
            auto cursor = base_->cursor();
            std::string_view old_key;
            size_t at = 0;
            auto emit = [&](std::string_view key) {
                merged.emplace_back(key);
                merged_strings += StringHeap(merged.back());
                observe(cursor.memory());
            };
            while (cursor.next(old_key)) {
                while (at < changes.size() && Compare(changes[at].key, old_key) < 0) {
                    if (changes[at].present) emit(changes[at].key);
                    ++at;
                }
                if (at < changes.size() && Compare(changes[at].key, old_key) == 0) {
                    if (changes[at].present) emit(changes[at].key);
                    ++at;
                } else emit(old_key);
            }
            while (at < changes.size()) {
                if (changes[at].present) emit(changes[at].key);
                ++at;
            }
            observe(cursor.memory());
        }
        auto replacement = std::make_unique<Base>(merged, restart_, max_key_, encoding_);
        observe(BaseBuildPeak(replacement.get()));
        // Publication is serial. All active key identities survive the new
        // base's changed ranks because deltas never reference those ranks.
        base_ = std::move(replacement);
        frozen_.reset();
        source_ = new_source_sequence;
        refresh_memory();
        observe();
    }
    uint64_t live_count() const { return live_; }
    uint64_t source_seq() const { return source_; }
    size_t overlay_size() const { return active_->size() + (frozen_ ? frozen_->size() : 0); }
    bool frozen() const { return bool(frozen_); }
    Memory memory() const { return owned_; }
    Memory base_memory() const { return membership_detail::HeapObject(base_.get()); }
    Memory overlay_memory() const {
        return membership_detail::Add(membership_detail::HeapObject(active_.get()),
                                      membership_detail::HeapObject(frozen_.get()));
    }
    Memory last_merge_peak() const { return merge_peak_; }
    Memory last_update_peak() const { return update_peak_; }
    Memory construction_peak() const { return construction_peak_; }
};

} // namespace exactkeys
