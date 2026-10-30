#pragma once

// Standalone representation experiment, not an Axiom storage-engine feature.
//
// A certified finite domain supplies exact stable integer coordinates. This
// header represents occupancy, not the original keys or a learned predictor.
// All successful contains() answers are exact for the supplied snapshot; false
// means UNKNOWN. A newer overwrite may conservatively hide an older positive.
//
// The caller serializes set/freeze/merge. Freeze is a deterministic simulation
// of a publication handoff, not a concurrent implementation. There is no WAL,
// lock manager, durability, or restart protocol here. Native FK integration
// needs the separate existence-proof/commit protocol documented in research.
//
// Positions have immutable 16-bit block-local coordinates. Codec choice is
// based on actual payload bytes, not on benchmark-derived tuning constants.
// Overlay capacity is explicitly supplied by the harness and never grows.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace positive {

struct Memory {
    std::size_t requested = 0;
    std::size_t usable = 0;
    Memory& operator+=(Memory other) {
        requested += other.requested;
        usable += other.usable;
        return *this;
    }
};

// Requested capacities and allocator-usable capacities are both reported.
// Allocator arena metadata, fragmentation and process RSS are intentionally not
// inferred from these counts; the harness reports process memory separately.
template <class T>
inline Memory VectorMemory(const std::vector<T>& values) {
    Memory result{values.capacity() * sizeof(T), values.capacity() * sizeof(T)};
#if defined(__GLIBC__)
    if (values.capacity()) result.usable = malloc_usable_size(
        const_cast<void*>(static_cast<const void*>(values.data())));
#endif
    return result;
}

class Certificate {
public:
    Certificate(std::uint64_t domain, const std::vector<std::uint8_t>& occupancy,
                std::uint64_t source_seq, std::size_t overlay_limit,
                bool force_bitmap = false)
        : domain_(domain), source_seq_(source_seq), latest_seq_(source_seq),
          overlay_limit_(overlay_limit), force_bitmap_(force_bitmap),
          active_(overlay_limit) {
        if (!domain || domain > kIdMask || domain != occupancy.size())
            throw std::invalid_argument("certificate domain/occupancy mismatch");
        const std::uint64_t block_count = (domain + kBlockSlots - 1) / kBlockSlots;
        if (block_count > std::numeric_limits<std::size_t>::max())
            throw std::length_error("too many coordinate blocks");
        blocks_.reserve(static_cast<std::size_t>(block_count));
        std::vector<std::uint64_t> workspace(kBlockWords, 0);
        for (std::uint64_t first = 0; first < domain; first += kBlockSlots) {
            const auto count = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(kBlockSlots, domain - first));
            std::fill(workspace.begin(), workspace.end(), 0);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (occupancy[static_cast<std::size_t>(first + i)]) {
                    workspace[i / kWordBits] |= std::uint64_t{1} << (i % kWordBits);
                    ++live_count_;
                }
            }
            blocks_.push_back(Block::Build(count, workspace, force_bitmap_));
        }
    }

    Certificate(const Certificate&) = delete;
    Certificate& operator=(const Certificate&) = delete;
    Certificate(Certificate&&) = default;
    Certificate& operator=(Certificate&&) = default;

    // Exact positive or UNKNOWN. The per-entry sequence avoids invalidating
    // every old snapshot when an unrelated coordinate is inserted. This still
    // stores only the latest version per coordinate, so overwritten history
    // deliberately falls back instead of being reconstructed incorrectly.
    bool contains(std::uint64_t id, std::uint64_t snapshot) const noexcept {
        if (id >= domain_ || snapshot < source_seq_) return false;
        if (const auto* entry = active_.Find(id))
            return entry->seq <= snapshot && IsPresent(entry->tagged);
        if (has_frozen_)
            if (const auto* entry = frozen_.Find(id))
                return entry->seq <= snapshot && IsPresent(entry->tagged);
        return BaseContains(id);
    }

    bool current(std::uint64_t id) const noexcept {
        if (id >= domain_) return false;
        if (const auto* entry = active_.Find(id)) return IsPresent(entry->tagged);
        if (has_frozen_)
            if (const auto* entry = frozen_.Find(id)) return IsPresent(entry->tagged);
        return BaseContains(id);
    }

    void set(std::uint64_t id, bool present, std::uint64_t seq) {
        if (id >= domain_) throw std::out_of_range("coordinate outside certified domain");
        if (seq < latest_seq_) throw std::invalid_argument("nonmonotone update sequence");
        const bool previous = current(id);
        active_.Set(id, present, seq); // May reject capacity before changing counters.
        if (previous != present) {
            if (present) ++live_count_;
            else --live_count_;
        }
        latest_seq_ = seq;
    }

    // Future writes go to a fresh active overlay. Reads retain both overlays.
    void freeze() {
        if (has_frozen_) throw std::logic_error("only one frozen overlay is permitted");
        Overlay fresh(overlay_limit_); // Allocation failure leaves state unchanged.
        frozen_ = std::move(active_);
        active_ = std::move(fresh);
        frozen_cut_ = latest_seq_;
        has_frozen_ = true;
        last_merge_peak_ = memory();
        last_merge_rebuilt_blocks_ = 0;
        last_merge_scanned_slots_ = 0;
    }

    // Fold the frozen latest-value delta. Active values always take precedence,
    // including updates to positions also present in the frozen overlay.
    // Raising source_seq makes older snapshots explicitly UNKNOWN. All frozen
    // updates must precede that new source boundary.
    void merge(std::uint64_t new_source_seq) {
        const auto required_cut = has_frozen_ ? frozen_cut_ : latest_seq_;
        if (new_source_seq < required_cut || new_source_seq < source_seq_ ||
            new_source_seq > latest_seq_)
            throw std::invalid_argument("merge source must cover the frozen cut");
        if (!has_frozen_) freeze();

        std::vector<std::uint64_t> changes;
        changes.reserve(frozen_.size());
        for (const auto& entry : frozen_.entries())
            if (entry.tagged) changes.push_back(entry.tagged);
        std::sort(changes.begin(), changes.end(), [](std::uint64_t a, std::uint64_t b) {
            return (a & kIdMask) < (b & kIdMask);
        });
        std::vector<std::uint64_t> workspace(kBlockWords, 0);
        const Memory scratch_heap = Add(VectorMemory(changes), VectorMemory(workspace));
        const Memory scratch = Add(scratch_heap,
            Memory{sizeof(changes) + sizeof(workspace) + sizeof(Block),
                   sizeof(changes) + sizeof(workspace) + sizeof(Block)});
        Memory owned = memory();
        ObservePeak(Add(owned, scratch));

        for (std::size_t begin = 0; begin < changes.size();) {
            const auto block_index = static_cast<std::size_t>(DecodeId(changes[begin]) / kBlockSlots);
            auto& old = blocks_[block_index];
            old.Decode(workspace);
            std::size_t end = begin;
            while (end < changes.size() && DecodeId(changes[end]) / kBlockSlots == block_index) {
                const auto local = static_cast<std::uint32_t>(DecodeId(changes[end]) % kBlockSlots);
                auto& word = workspace[local / kWordBits];
                const std::uint64_t mask = std::uint64_t{1} << (local % kWordBits);
                if (IsPresent(changes[end])) word |= mask;
                else word &= ~mask;
                ++end;
            }
            const Memory old_payload = old.HeapMemory();
            Block replacement = Block::Build(old.slots, workspace, force_bitmap_);
            const Memory new_payload = replacement.HeapMemory();
            ObservePeak(Add(Add(owned, scratch), new_payload));
            old = std::move(replacement);
            owned.requested = owned.requested - old_payload.requested + new_payload.requested;
            owned.usable = owned.usable - old_payload.usable + new_payload.usable;
            ++last_merge_rebuilt_blocks_;
            last_merge_scanned_slots_ += old.slots;
            begin = end;
        }
        source_seq_ = new_source_seq;
        frozen_ = Overlay();
        has_frozen_ = false;
        // The active overlay is intentionally retained across publication.
    }

    bool frozen() const noexcept { return has_frozen_; }
    std::size_t overlay_size() const noexcept {
        return active_.size() + (has_frozen_ ? frozen_.size() : 0);
    }
    std::uint64_t source_seq() const noexcept { return source_seq_; }
    std::uint64_t live_count() const noexcept { return live_count_; }
    std::uint64_t domain() const noexcept { return domain_; }
    std::size_t last_merge_peak_requested() const noexcept { return last_merge_peak_.requested; }
    std::size_t last_merge_peak_usable() const noexcept { return last_merge_peak_.usable; }
    std::size_t last_merge_rebuilt_blocks() const noexcept { return last_merge_rebuilt_blocks_; }
    std::uint64_t last_merge_scanned_slots() const noexcept { return last_merge_scanned_slots_; }

    Memory memory() const {
        Memory bytes{sizeof(*this), sizeof(*this)};
        bytes += VectorMemory(blocks_);
        for (const auto& block : blocks_) bytes += block.HeapMemory();
        bytes += active_.HeapMemory();
        bytes += frozen_.HeapMemory();
        return bytes;
    }

    Memory base_memory() const {
        Memory bytes = VectorMemory(blocks_);
        for (const auto& block : blocks_) bytes += block.HeapMemory();
        return bytes;
    }

    Memory overlay_memory() const { return Add(active_.HeapMemory(), frozen_.HeapMemory()); }

    std::size_t sparse_blocks() const noexcept {
        return static_cast<std::size_t>(std::count_if(blocks_.begin(), blocks_.end(),
            [](const Block& b) { return b.mode == Mode::SparsePresent || b.mode == Mode::SparseAbsent; }));
    }
    std::size_t bitmap_blocks() const noexcept {
        return static_cast<std::size_t>(std::count_if(blocks_.begin(), blocks_.end(),
            [](const Block& b) { return b.mode == Mode::Bitmap; }));
    }

private:
    static constexpr std::uint32_t kLocalBits = std::numeric_limits<std::uint16_t>::digits;
    static constexpr std::uint32_t kBlockSlots = std::uint32_t{1} << kLocalBits;
    static constexpr std::uint32_t kWordBits = std::numeric_limits<std::uint64_t>::digits;
    static constexpr std::uint32_t kBlockWords = kBlockSlots / kWordBits;
    static constexpr std::uint64_t kPresent = std::uint64_t{1} << (kWordBits - 1);
    static constexpr std::uint64_t kIdMask = kPresent - 1;

    enum class Mode : std::uint8_t { AllAbsent, AllPresent, SparseAbsent, SparsePresent, Bitmap };

    static Memory Add(Memory a, Memory b) { a += b; return a; }
    static bool IsPresent(std::uint64_t tagged) noexcept { return (tagged & kPresent) != 0; }
    static std::uint64_t DecodeId(std::uint64_t tagged) noexcept { return (tagged & kIdMask) - 1; }

    struct Block {
        std::uint32_t slots = 0;
        Mode mode = Mode::AllAbsent;
        std::vector<std::uint16_t> sparse;
        std::vector<std::uint64_t> bitmap;

        static Block Build(std::uint32_t slots, const std::vector<std::uint64_t>& bits,
                           bool force_bitmap) {
            Block result;
            result.slots = slots;
            const std::size_t words = (slots + kWordBits - 1) / kWordBits;
            std::uint32_t present = 0;
            for (std::size_t w = 0; w < words; ++w)
                present += static_cast<std::uint32_t>(__builtin_popcountll(bits[w]));
            if (!force_bitmap && (!present || present == slots)) {
                result.mode = present ? Mode::AllPresent : Mode::AllAbsent;
                return result;
            }
            const bool encode_present = present <= slots - present;
            const std::uint32_t minority = encode_present ? present : slots - present;
            if (!force_bitmap && std::size_t{minority} * sizeof(std::uint16_t) <
                                     words * sizeof(std::uint64_t)) {
                result.mode = encode_present ? Mode::SparsePresent : Mode::SparseAbsent;
                result.sparse.reserve(minority);
                for (std::size_t w = 0; w < words; ++w) {
                    std::uint64_t word = encode_present ? bits[w] : ~bits[w];
                    if (w + 1 == words && slots % kWordBits)
                        word &= (std::uint64_t{1} << (slots % kWordBits)) - 1;
                    while (word) {
                        const auto bit = static_cast<unsigned>(__builtin_ctzll(word));
                        result.sparse.push_back(static_cast<std::uint16_t>(w * kWordBits + bit));
                        word &= word - 1;
                    }
                }
            } else {
                result.mode = Mode::Bitmap;
                result.bitmap.assign(bits.begin(), bits.begin() + words);
            }
            return result;
        }

        bool Contains(std::uint16_t local) const noexcept {
            switch (mode) {
                case Mode::AllAbsent: return false;
                case Mode::AllPresent: return true;
                case Mode::SparseAbsent:
                    return !std::binary_search(sparse.begin(), sparse.end(), local);
                case Mode::SparsePresent:
                    return std::binary_search(sparse.begin(), sparse.end(), local);
                case Mode::Bitmap:
                    return (bitmap[local / kWordBits] >> (local % kWordBits)) & 1;
            }
            return false;
        }

        void Decode(std::vector<std::uint64_t>& output) const {
            const std::size_t words = (slots + kWordBits - 1) / kWordBits;
            if (mode == Mode::Bitmap) {
                std::copy(bitmap.begin(), bitmap.end(), output.begin());
                return;
            }
            const bool default_present = mode == Mode::AllPresent || mode == Mode::SparseAbsent;
            std::fill(output.begin(), output.begin() + words,
                      default_present ? std::numeric_limits<std::uint64_t>::max() : 0);
            if (default_present && slots % kWordBits)
                output[words - 1] &= (std::uint64_t{1} << (slots % kWordBits)) - 1;
            for (const auto local : sparse)
                output[local / kWordBits] ^= std::uint64_t{1} << (local % kWordBits);
        }

        Memory HeapMemory() const { return Add(VectorMemory(sparse), VectorMemory(bitmap)); }
    };

    class Overlay {
    public:
        struct Entry { std::uint64_t tagged = 0; std::uint64_t seq = 0; };
        Overlay() = default;
        explicit Overlay(std::size_t limit) : limit_(limit) {
            if (!limit || limit > std::numeric_limits<std::size_t>::max() / 2)
                throw std::invalid_argument("invalid explicit overlay capacity");
            const std::size_t needed = limit * 2; // At most 1/2 full for linear probing.
            std::size_t capacity = 1;
            while (capacity < needed) {
                if (capacity > std::numeric_limits<std::size_t>::max() / 2)
                    throw std::length_error("overlay capacity overflow");
                capacity *= 2;
            }
            slots_.resize(capacity);
        }
        Overlay(const Overlay&) = delete;
        Overlay& operator=(const Overlay&) = delete;
        Overlay(Overlay&&) = default;
        Overlay& operator=(Overlay&&) = default;

        const Entry* Find(std::uint64_t id) const noexcept {
            if (slots_.empty()) return nullptr;
            const auto key = id + 1;
            const std::size_t mask = slots_.size() - 1;
            std::size_t slot = static_cast<std::size_t>(Hash(id)) & mask;
            for (;;) {
                const auto& candidate = slots_[slot];
                if (!candidate.tagged) return nullptr;
                if ((candidate.tagged & kIdMask) == key) return &candidate;
                slot = (slot + 1) & mask;
            }
        }

        void Set(std::uint64_t id, bool present, std::uint64_t seq) {
            const auto key = id + 1;
            const std::size_t mask = slots_.size() - 1;
            std::size_t slot = static_cast<std::size_t>(Hash(id)) & mask;
            for (;;) {
                auto& candidate = slots_[slot];
                if (!candidate.tagged || (candidate.tagged & kIdMask) == key) {
                    if (!candidate.tagged) {
                        if (size_ == limit_) throw std::length_error("explicit overlay limit reached");
                        ++size_;
                    }
                    candidate.tagged = key | (present ? kPresent : 0);
                    candidate.seq = seq;
                    return;
                }
                slot = (slot + 1) & mask;
            }
        }
        std::size_t size() const noexcept { return size_; }
        const std::vector<Entry>& entries() const noexcept { return slots_; }
        Memory HeapMemory() const { return VectorMemory(slots_); }
    private:
        static std::uint64_t Hash(std::uint64_t value) noexcept {
            value += UINT64_C(0x9e3779b97f4a7c15);
            value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
            value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
            return value ^ (value >> 31);
        }
        std::size_t limit_ = 0;
        std::size_t size_ = 0;
        std::vector<Entry> slots_;
    };

    bool BaseContains(std::uint64_t id) const noexcept {
        return blocks_[static_cast<std::size_t>(id / kBlockSlots)].Contains(
            static_cast<std::uint16_t>(id % kBlockSlots));
    }
    void ObservePeak(Memory bytes) noexcept {
        last_merge_peak_.requested = std::max(last_merge_peak_.requested, bytes.requested);
        last_merge_peak_.usable = std::max(last_merge_peak_.usable, bytes.usable);
    }

    std::uint64_t domain_ = 0;
    std::uint64_t source_seq_ = 0;
    std::uint64_t latest_seq_ = 0;
    std::uint64_t frozen_cut_ = 0;
    std::uint64_t live_count_ = 0;
    std::size_t overlay_limit_ = 0;
    bool force_bitmap_ = false;
    bool has_frozen_ = false;
    std::vector<Block> blocks_;
    Overlay active_;
    Overlay frozen_;
    Memory last_merge_peak_;
    std::size_t last_merge_rebuilt_blocks_ = 0;
    std::uint64_t last_merge_scanned_slots_ = 0;
};

} // namespace positive
