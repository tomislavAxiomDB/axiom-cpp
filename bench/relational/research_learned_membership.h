#pragma once

// Serial learned-positive experiment. The inverse is trained, never trusted as
// an identity test. All accepted candidates reconstruct certified actual bytes
// and length. No key fences, corpus IDs, or external key oracle are retained.
#include "research_learned_key_model.h"
#include <memory>

namespace exactkeys {
namespace learned_membership_detail {
inline Memory Add(Memory a, Memory b) { a += b; return a; }
inline void Max(Memory& a, Memory b) {
    a.requested = std::max(a.requested, b.requested);
    a.usable = std::max(a.usable, b.usable);
}
inline Memory StringHeap(const std::string& value) {
    const auto pointer = reinterpret_cast<std::uintptr_t>(value.data());
    const auto start = reinterpret_cast<std::uintptr_t>(&value);
    if (pointer >= start && pointer < start + sizeof(value)) return {};
    Memory m{value.capacity() + 1, value.capacity() + 1};
#if defined(__GLIBC__)
    m.usable = malloc_usable_size(const_cast<char*>(value.data()));
#endif
    return m;
}
template<class T> inline Memory Owned(const T* object) {
    if (!object) return {};
    auto m = object->memory();
#if defined(__GLIBC__)
    m.usable += malloc_usable_size(const_cast<T*>(object)) - sizeof(T);
#endif
    return m;
}
template<class T> inline Memory ObjectPeak(const T* object, Memory peak) {
#if defined(__GLIBC__)
    peak.usable += malloc_usable_size(const_cast<T*>(object)) - sizeof(T);
#endif
    return peak;
}
inline int Compare(std::string_view a, std::string_view b) {
    const size_t length = std::min(a.size(), b.size());
    const int order = length ? std::memcmp(a.data(), b.data(), length) : 0;
    return order ? order : a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
}
} // namespace learned_membership_detail

struct LearnedLookupStats {
    uint64_t queries = 0;
    uint64_t inverse_direct_hits = 0; // Exact identity hits, including revoked keys.
    uint64_t inverse_direct_accepts = 0;
    uint64_t search_fallbacks = 0;
    uint64_t inverse_candidates = 0;
    uint64_t candidate_decodes = 0;
    uint64_t fallback_decodes = 0;
};

class LearnedMembership {
    struct Inverse {
        size_t feature_offset = 0;
        uint64_t minimum = 0, range = 0;
        unsigned fitted_degree = 0;
        std::array<long double, 4> coefficients{};
    };
    size_t count_ = 0, block_entries_ = 0, max_key_ = 0, radius_ = 0;
    unsigned degree_ = 0;
    bool model_only_ = false, plain_mode_ = false;
    uint64_t source_ = 0, latest_ = 0;
    size_t revoked_count_ = 0;
    std::unique_ptr<LearnedKeyModel> model_;
    std::unique_ptr<Base> plain_;
    Inverse inverse_;
    // Prefix population counts select valid coordinates. Their values count
    // bits in the model-owned validity bitmap; the bitmap is not duplicated.
    std::vector<uint32_t> select32_;
    std::vector<uint64_t> select64_;
    std::vector<uint64_t> revoked_;
    mutable std::string decode_;
    mutable LearnedLookupStats stats_;
    Memory construction_peak_{}, rebuild_peak_{};

    uint64_t Feature(std::string_view key) const {
        uint64_t value = 0;
        for (size_t j = 0; j < sizeof(uint64_t); ++j) {
            value <<= 8;
            if (inverse_.feature_offset < key.size() &&
                j < key.size() - inverse_.feature_offset)
                value |= static_cast<unsigned char>(key[inverse_.feature_offset + j]);
        }
        return value;
    }
    long double Normalize(uint64_t value) const {
        if (!inverse_.range) return 0;
        const long double difference = value >= inverse_.minimum ?
            static_cast<long double>(value - inverse_.minimum) :
            -static_cast<long double>(inverse_.minimum - value);
        return 2 * difference / inverse_.range - 1;
    }
    void TrainInverse(const std::vector<std::string>& keys) {
        if (keys.empty()) return;
        const auto& first = keys.front();
        const auto& last = keys.back();
        while (inverse_.feature_offset < std::min(first.size(), last.size()) &&
               first[inverse_.feature_offset] == last[inverse_.feature_offset])
            ++inverse_.feature_offset;
        inverse_.minimum = Feature(first);
        inverse_.range = Feature(last) - inverse_.minimum;
        std::array<long double, 7> moments{};
        std::array<long double, 4> rhs{};
        for (size_t i = 0; i < keys.size(); ++i) {
            const long double x = Normalize(Feature(keys[i]));
            long double power = 1;
            for (unsigned j = 0; j < moments.size(); ++j) {
                moments[j] += power;
                if (j < rhs.size()) rhs[j] += static_cast<long double>(i) * power;
                power *= x;
            }
        }
        unsigned fitted = inverse_.range ? degree_ : 0;
        for (;;) {
            std::array<std::array<long double, 5>, 4> matrix{};
            for (unsigned row = 0; row <= fitted; ++row) {
                for (unsigned col = 0; col <= fitted; ++col)
                    matrix[row][col] = moments[row + col];
                matrix[row][fitted + 1] = rhs[row];
            }
            bool nonsingular = true;
            for (unsigned pivot = 0; pivot <= fitted; ++pivot) {
                unsigned best = pivot;
                for (unsigned row = pivot + 1; row <= fitted; ++row)
                    if (std::fabs(matrix[row][pivot]) > std::fabs(matrix[best][pivot])) best = row;
                std::swap(matrix[pivot], matrix[best]);
                const auto divisor = matrix[pivot][pivot];
                if (std::fabs(divisor) <= std::numeric_limits<long double>::epsilon() * keys.size()) {
                    nonsingular = false;
                    break;
                }
                for (unsigned col = pivot; col <= fitted + 1; ++col) matrix[pivot][col] /= divisor;
                for (unsigned row = 0; row <= fitted; ++row) if (row != pivot) {
                    const auto factor = matrix[row][pivot];
                    for (unsigned col = pivot; col <= fitted + 1; ++col)
                        matrix[row][col] -= factor * matrix[pivot][col];
                }
            }
            if (nonsingular) {
                inverse_.coefficients.fill(0);
                inverse_.fitted_degree = fitted;
                for (unsigned j = 0; j <= fitted; ++j) {
                    inverse_.coefficients[j] = matrix[j][fitted + 1];
                    if (!std::isfinite(inverse_.coefficients[j]))
                        throw std::runtime_error("nonfinite learned inverse parameter");
                }
                break;
            }
            if (!fitted) throw std::runtime_error("singular constant inverse model");
            fitted = fitted == 3 ? 1 : 0;
        }
        const Memory workspace{sizeof(moments) + sizeof(rhs) +
                                   sizeof(std::array<std::array<long double, 5>, 4>),
                               sizeof(moments) + sizeof(rhs) +
                                   sizeof(std::array<std::array<long double, 5>, 4>)};
        learned_membership_detail::Max(construction_peak_,
            learned_membership_detail::Add(memory(), workspace));
    }
    size_t Predict(std::string_view key) const {
        const long double x = Normalize(Feature(key));
        long double rank = inverse_.coefficients[inverse_.fitted_degree];
        for (unsigned j = inverse_.fitted_degree; j; --j)
            rank = rank * x + inverse_.coefficients[j - 1];
        if (!(rank > 0)) return 0;
        if (rank >= count_ - 1) return count_ - 1;
        return static_cast<size_t>(std::floor(rank + 0.5L));
    }
    uint64_t Prefix(size_t word) const {
        return select64_.empty() ? select32_[word] : select64_[word];
    }
    size_t Select(size_t ordinal) const {
        if (select32_.empty() && select64_.empty()) return ordinal;
        const auto& words = model_->valid_words();
        size_t lo = 0, hi = words.size();
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (Prefix(mid + 1) <= ordinal) lo = mid + 1;
            else hi = mid;
        }
        uint64_t bits = words[lo];
        auto within = static_cast<size_t>(ordinal - Prefix(lo));
        while (within--) bits &= bits - 1;
        return lo * 64 + static_cast<size_t>(__builtin_ctzll(bits));
    }
    bool Revoked(size_t rank) const { return (revoked_[rank / 64] >> (rank % 64)) & 1; }
    bool Find(std::string_view key, size_t& rank, LearnedLookupStats* stats) const {
        if (plain_) {
            if (stats) ++stats->search_fallbacks;
            return plain_->find(key, rank);
        }
        if (!count_) return false;
        const size_t predicted = Predict(key);
        auto candidate = [&](size_t position) {
            if (stats) ++stats->inverse_candidates;
            if (!model_->valid(position)) return false;
            if (stats) ++stats->candidate_decodes;
            if (!model_->reconstruct(position, decode_))
                throw std::logic_error("certified model coordinate failed decoding");
            if (learned_membership_detail::Compare(decode_, key)) return false;
            rank = position;
            if (stats) {
                ++stats->inverse_direct_hits;
                if (!Revoked(position)) ++stats->inverse_direct_accepts;
            }
            return true;
        };
        if (candidate(predicted)) return true;
        const size_t distance = std::min(radius_, std::max(predicted, count_ - 1 - predicted));
        for (size_t offset = 1; offset <= distance; ++offset) {
            if (offset <= predicted && candidate(predicted - offset)) return true;
            if (offset <= count_ - 1 - predicted && candidate(predicted + offset)) return true;
        }
        if (stats) ++stats->search_fallbacks;
        size_t lo = 0, hi = valid_entries();
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            const size_t position = Select(mid);
            if (stats) ++stats->fallback_decodes;
            if (!model_->reconstruct(position, decode_))
                throw std::logic_error("rank-select returned uncertified model coordinate");
            const int comparison = learned_membership_detail::Compare(decode_, key);
            if (!comparison) { rank = position; return true; }
            if (comparison < 0) lo = mid + 1;
            else hi = mid;
        }
        return false;
    }
public:
    LearnedMembership(const std::vector<std::string>& keys, size_t block_entries,
                      size_t max_key_bytes, unsigned degree, bool model_only,
                      size_t candidate_radius, uint64_t source_seq = 0, bool plain = false)
        : count_(keys.size()), block_entries_(block_entries), max_key_(max_key_bytes),
          radius_(candidate_radius), degree_(degree), model_only_(model_only),
          plain_mode_(plain), source_(source_seq), latest_(source_seq) {
        using namespace learned_membership_detail;
        if (!block_entries || !max_key_bytes || max_key_bytes > 4096 ||
            (degree != 0 && degree != 1 && degree != 3))
            throw std::invalid_argument("invalid learned membership configuration");
        if (plain) {
            plain_ = std::make_unique<Base>(keys, block_entries, max_key_bytes, Encoding::Plain);
            construction_peak_ = Add(Memory{sizeof(*this), sizeof(*this)},
                                     ObjectPeak(plain_.get(), plain_->build_peak()));
        } else {
            model_ = std::make_unique<LearnedKeyModel>(keys, block_entries, max_key_bytes, degree, model_only);
            construction_peak_ = Add(Memory{sizeof(*this), sizeof(*this)},
                                     ObjectPeak(model_.get(), model_->construction_peak()));
        }
        revoked_.resize(count_ / 64 + (count_ % 64 != 0));
        if (!plain) {
            decode_.reserve(max_key_);
            if (model_only && valid_entries() && valid_entries() != count_) {
                const auto& bits = model_->valid_words();
                if (valid_entries() <= std::numeric_limits<uint32_t>::max()) {
                    select32_.resize(bits.size() + 1);
                    for (size_t i = 0; i < bits.size(); ++i)
                        select32_[i + 1] = select32_[i] + __builtin_popcountll(bits[i]);
                } else {
                    select64_.resize(bits.size() + 1);
                    for (size_t i = 0; i < bits.size(); ++i)
                        select64_[i + 1] = select64_[i] + __builtin_popcountll(bits[i]);
                }
            }
            TrainInverse(keys);
        }
        Max(construction_peak_, memory());
        rebuild_peak_ = construction_peak_;
    }
    LearnedMembership(const LearnedMembership&) = delete;
    LearnedMembership& operator=(const LearnedMembership&) = delete;
    LearnedMembership(LearnedMembership&&) = default;
    LearnedMembership& operator=(LearnedMembership&&) = default;
    bool contains(std::string_view key, uint64_t snapshot) const {
        ++stats_.queries;
        if (key.size() > max_key_ || snapshot < source_) return false;
        size_t rank;
        return Find(key, rank, &stats_) && !Revoked(rank);
    }
    bool current(std::string_view key) const { return contains(key, latest_); }
    void set(std::string_view key, bool present, uint64_t sequence) {
        if (key.size() > max_key_) throw std::invalid_argument("key exceeds prototype bound");
        if (sequence < latest_) throw std::invalid_argument("nonmonotone mutation sequence");
        if (!present) {
            size_t rank;
            if (Find(key, rank, nullptr) && !Revoked(rank)) {
                revoked_[rank / 64] |= uint64_t{1} << (rank % 64);
                ++revoked_count_;
            }
        }
        // Insertions and reinsertions never clear revocation. They remain
        // UNKNOWN until a rebuild certifies a new authoritative snapshot.
        latest_ = sequence;
    }
    void rebuild(const std::vector<std::string>& current_keys, uint64_t new_source_seq) {
        using namespace learned_membership_detail;
        if (new_source_seq < latest_ || new_source_seq < source_)
            throw std::invalid_argument("rebuild must cover every observed mutation");
        const auto old_memory = memory();
        auto replacement = std::make_unique<LearnedMembership>(current_keys, block_entries_, max_key_,
            degree_, model_only_, radius_, new_source_seq, plain_mode_);
        const Memory peak = Add(old_memory,
            ObjectPeak(replacement.get(), replacement->construction_peak()));
        const auto previous_stats = stats_;
        *this = std::move(*replacement);
        stats_ = previous_stats;
        rebuild_peak_ = peak;
        // Input current_keys is caller-owned source-snapshot workspace. The
        // harness must charge its materialization separately during rebuild.
    }
    size_t size() const { return count_; }
    uint64_t source_seq() const { return source_; }
    size_t valid_entries() const { return model_ ? model_->valid_entries() : count_; }
    size_t certified_entries() const { return valid_entries() - revoked_count_; }
    size_t revoked_entries() const { return revoked_count_; }
    unsigned inverse_degree() const { return inverse_.fitted_degree; }
    LearnedLookupStats stats() const { return stats_; }
    void reset_stats() const { stats_ = {}; }
    Memory memory() const {
        using namespace learned_membership_detail;
        return Add(Memory{sizeof(*this), sizeof(*this)},
                   Add(Add(Owned(model_.get()), Owned(plain_.get())),
                       Add(Add(VectorMemory(select32_), VectorMemory(select64_)),
                           Add(VectorMemory(revoked_), StringHeap(decode_)))));
    }
    Memory base_memory() const {
        return learned_membership_detail::Add(learned_membership_detail::Owned(model_.get()),
                                               learned_membership_detail::Owned(plain_.get()));
    }
    Memory router_memory() const {
        return learned_membership_detail::Add(Memory{sizeof(inverse_), sizeof(inverse_)},
            learned_membership_detail::Add(VectorMemory(select32_), VectorMemory(select64_)));
    }
    Memory revocation_memory() const { return VectorMemory(revoked_); }
    Memory construction_peak() const { return construction_peak_; }
    Memory last_rebuild_peak() const { return rebuild_peak_; }
    size_t model_parameter_bytes() const { return model_ ? model_->model_parameter_bytes() : 0; }
    size_t residual_payload_bytes() const { return model_ ? model_->residual_payload_bytes() : 0; }
    size_t raw_payload_bytes() const { return model_ ? model_->raw_payload_bytes() : 0; }
    size_t literal_prefix_bytes() const { return model_ ? model_->literal_prefix_bytes() : 0; }
};

} // namespace exactkeys
