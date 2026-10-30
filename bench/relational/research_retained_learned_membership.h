#pragma once

// Serial retained-coordinate experiment. Each admitted layer keeps its trained
// generator and rank coordinates. Newly observed identities remain UNKNOWN
// until recertification trains a useful new layer. This has no native database
// concurrency/recovery implementation and no resident full-key delta cache.
#include "research_learned_membership.h"

namespace exactkeys {

class RetainedLearnedMembership {
    size_t block_entries_, max_key_, radius_;
    unsigned degree_;
    uint64_t source_, latest_;
    std::vector<std::unique_ptr<LearnedMembership>> layers_;
    mutable uint64_t logical_queries_ = 0;
    mutable LearnedLookupStats excluded_{};
    Memory construction_peak_{}, rebuild_peak_{};
    size_t discarded_layers_ = 0;

    static constexpr std::array<uint64_t LearnedLookupStats::*, 7> Counters() {
        return {{&LearnedLookupStats::queries, &LearnedLookupStats::inverse_direct_hits,
                 &LearnedLookupStats::inverse_direct_accepts, &LearnedLookupStats::search_fallbacks,
                 &LearnedLookupStats::inverse_candidates, &LearnedLookupStats::candidate_decodes,
                 &LearnedLookupStats::fallback_decodes}};
    }
    static void AddStats(LearnedLookupStats& a, const LearnedLookupStats& b) {
        for (const auto member : Counters()) a.*member += b.*member;
    }
    static LearnedLookupStats Difference(LearnedLookupStats a, const LearnedLookupStats& b) {
        for (const auto member : Counters()) a.*member -= b.*member;
        return a;
    }
    LearnedLookupStats RawStats() const {
        LearnedLookupStats result;
        for (const auto& layer : layers_) AddStats(result, layer->stats());
        return result;
    }
    void ExcludeSince(const LearnedLookupStats& before) const {
        AddStats(excluded_, Difference(RawStats(), before));
    }
    void Validate(const std::vector<std::string>& keys) const {
        for (size_t i = 0; i < keys.size(); ++i) {
            if (keys[i].size() > max_key_ ||
                (i && learned_membership_detail::Compare(keys[i - 1], keys[i]) >= 0))
                throw std::invalid_argument("retained input must be bounded sorted unique bytes");
        }
    }
    bool Probe(std::string_view key, uint64_t snapshot) const {
        for (const auto& layer : layers_) if (layer->contains(key, snapshot)) return true;
        return false;
    }
    void Admit(std::unique_ptr<LearnedMembership> candidate, Memory workspace, Memory& peak) {
        using namespace learned_membership_detail;
        if (!candidate->valid_entries()) {
            ++discarded_layers_;
            return;
        }
        // Explicit overlapping allocation makes directory-growth peak visible.
        if (layers_.size() == layers_.capacity()) {
            std::vector<std::unique_ptr<LearnedMembership>> replacement;
            replacement.reserve(layers_.size() + 1);
            Max(peak, Add(Add(Add(memory(), workspace), Owned(candidate.get())),
                          Add(VectorMemory(replacement), Memory{sizeof(replacement), sizeof(replacement)})));
            for (auto& layer : layers_) replacement.push_back(std::move(layer));
            layers_.swap(replacement);
        }
        layers_.push_back(std::move(candidate));
        Max(peak, Add(memory(), workspace));
    }
public:
    RetainedLearnedMembership(const std::vector<std::string>& keys, size_t block_entries,
                             size_t max_key_bytes, unsigned degree, bool model_only,
                             size_t candidate_radius, uint64_t source_seq = 0, bool plain = false)
        : block_entries_(block_entries), max_key_(max_key_bytes), radius_(candidate_radius),
          degree_(degree), source_(source_seq), latest_(source_seq) {
        using namespace learned_membership_detail;
        if (!model_only || plain || !block_entries || !max_key_bytes || max_key_bytes > 4096 ||
            (degree != 0 && degree != 1 && degree != 3))
            throw std::invalid_argument("retained layers require model-only configuration");
        Validate(keys);
        auto initial = std::make_unique<LearnedMembership>(keys, block_entries_, max_key_,
            degree_, true, radius_, source_);
        construction_peak_ = Add(memory(), ObjectPeak(initial.get(), initial->construction_peak()));
        Admit(std::move(initial), {}, construction_peak_);
        rebuild_peak_ = construction_peak_;
    }
    RetainedLearnedMembership(const RetainedLearnedMembership&) = delete;
    RetainedLearnedMembership& operator=(const RetainedLearnedMembership&) = delete;
    bool contains(std::string_view key, uint64_t snapshot) const {
        ++logical_queries_;
        if (key.size() > max_key_ || snapshot < source_) return false;
        return Probe(key, snapshot);
    }
    bool current(std::string_view key) const { return contains(key, latest_); }
    void set(std::string_view key, bool present, uint64_t sequence) {
        if (key.size() > max_key_) throw std::invalid_argument("key exceeds retained prototype bound");
        if (sequence < latest_) throw std::invalid_argument("nonmonotone retained mutation sequence");
        // Every layer sees deletion: the same key can have an old revoked
        // coordinate and a newer recertified coordinate after reinsertion.
        for (auto& layer : layers_) layer->set(key, present, sequence);
        latest_ = sequence;
    }
    void rebuild(const std::vector<std::string>& current_keys, uint64_t new_source_seq) {
        using namespace learned_membership_detail;
        if (new_source_seq < source_ || new_source_seq < latest_)
            throw std::invalid_argument("retained rebuild predates observed mutations");
        Validate(current_keys);
        const size_t covered = certified_entries();
        if (covered > current_keys.size())
            throw std::invalid_argument("retained source omitted an unrevoked member");
        const size_t unmatched_count = current_keys.size() - covered;
        std::vector<std::string> unmatched;
        unmatched.reserve(unmatched_count);
        Memory string_heap{};
        auto workspace = [&] {
            return Add(Memory{sizeof(unmatched), sizeof(unmatched)},
                       Add(VectorMemory(unmatched), string_heap));
        };
        Memory peak = Add(memory(), workspace());
        size_t matched = 0;
        const auto before_filter = RawStats();
        try {
            for (const auto& key : current_keys) {
                if (Probe(key, new_source_seq)) {
                    ++matched;
                } else {
                    // With unique source keys and disjoint current certificates,
                    // this also proves that every old live certificate remains
                    // in the source. Missing delete hooks are rejected safely.
                    if (unmatched.size() == unmatched_count)
                        throw std::invalid_argument("retained source omitted an unrevoked member");
                    unmatched.push_back(key);
                    string_heap += StringHeap(unmatched.back());
                    Max(peak, Add(memory(), workspace()));
                }
            }
            if (matched != covered || unmatched.size() != unmatched_count)
                throw std::invalid_argument("retained certification/source population mismatch");
        } catch (...) {
            ExcludeSince(before_filter);
            throw;
        }
        ExcludeSince(before_filter);
        if (!unmatched.empty()) {
            auto candidate = std::make_unique<LearnedMembership>(unmatched, block_entries_, max_key_,
                degree_, true, radius_, new_source_seq);
            Max(peak, Add(Add(memory(), workspace()),
                          ObjectPeak(candidate.get(), candidate->construction_peak())));
            Admit(std::move(candidate), workspace(), peak);
        }
        source_ = latest_ = new_source_seq;
        rebuild_peak_ = peak;
        // current_keys belongs to the caller's source snapshot. The copied
        // unmatched strings above are ours and included in peak. Caller source
        // materialization, if any, must also be included by the harness.
    }
    size_t size() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->size(); return result;
    }
    uint64_t source_seq() const { return source_; }
    size_t valid_entries() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->valid_entries(); return result;
    }
    size_t certified_entries() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->certified_entries(); return result;
    }
    size_t revoked_entries() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->revoked_entries(); return result;
    }
    size_t layer_count() const { return layers_.size(); }
    size_t discarded_layers() const { return discarded_layers_; }
    unsigned inverse_degree() const { return layers_.empty() ? 0 : layers_.front()->inverse_degree(); }
    LearnedLookupStats stats() const {
        auto result = Difference(RawStats(), excluded_);
        result.queries = logical_queries_;
        return result;
    }
    void reset_stats() const {
        logical_queries_ = 0; excluded_ = {};
        for (const auto& layer : layers_) layer->reset_stats();
    }
    Memory memory() const {
        using namespace learned_membership_detail;
        Memory result = Add(Memory{sizeof(*this), sizeof(*this)}, VectorMemory(layers_));
        for (const auto& layer : layers_) result += Owned(layer.get());
        return result;
    }
    Memory base_memory() const {
        Memory result; for (const auto& layer : layers_) result += layer->base_memory(); return result;
    }
    Memory router_memory() const {
        Memory result; for (const auto& layer : layers_) result += layer->router_memory(); return result;
    }
    Memory revocation_memory() const {
        Memory result; for (const auto& layer : layers_) result += layer->revocation_memory(); return result;
    }
    Memory construction_peak() const { return construction_peak_; }
    Memory last_rebuild_peak() const { return rebuild_peak_; }
    size_t model_parameter_bytes() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->model_parameter_bytes(); return result;
    }
    size_t residual_payload_bytes() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->residual_payload_bytes(); return result;
    }
    size_t raw_payload_bytes() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->raw_payload_bytes(); return result;
    }
    size_t literal_prefix_bytes() const {
        size_t result = 0; for (const auto& layer : layers_) result += layer->literal_prefix_bytes(); return result;
    }
};

} // namespace exactkeys
