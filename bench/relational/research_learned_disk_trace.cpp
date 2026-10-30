// Trace export only: retain the qualified fixture/model implementation unchanged.
// The full corpus and ID maps below are harness/oracle state, never model inputs.
#define main retained_membership_original_main
#include "research_retained_learned_membership.cpp"
#undef main
#include <deque>
#include <limits>
#include <numeric>

namespace disk_trace {
class IdSet {
    std::vector<size_t> ids_, positions_;
    static constexpr size_t absent = std::numeric_limits<size_t>::max();
public:
    explicit IdSet(size_t domain) : positions_(domain, absent) {}
    bool has(size_t id) const { return positions_.at(id) != absent; }
    void add(size_t id) {
        require(!has(id), "duplicate ID insertion");
        positions_[id] = ids_.size(); ids_.push_back(id);
    }
    void erase(size_t id) {
        require(has(id), "missing ID deletion");
        const size_t pos = positions_[id];
        ids_[pos] = ids_.back(); positions_[ids_[pos]] = pos;
        ids_.pop_back(); positions_[id] = absent;
    }
    void erase_if_present(size_t id) { if (has(id)) erase(id); }
    void clear() { for (size_t id : ids_) positions_[id] = absent; ids_.clear(); }
    size_t size() const { return ids_.size(); }
    size_t choose(std::mt19937_64& rng) const {
        require(!ids_.empty(), "empty query population");
        return ids_[std::uniform_int_distribution<size_t>(0, ids_.size() - 1)(rng)];
    }
    std::vector<size_t> sorted() const {
        auto out = ids_; std::sort(out.begin(), out.end()); return out;
    }
};

static void ids_json(std::ostream& out, const std::vector<size_t>& ids) {
    out << '[';
    for (size_t i = 0; i < ids.size(); ++i) { if (i) out << ','; out << ids[i]; }
    out << ']';
}
static void check_config(const Config& c) {
    require(c.entries >= 4 && c.mutations >= 2 && c.merge_every && c.block_entries,
            "invalid export dimensions");
    require(c.max_key_bytes == 4096 && c.degree == 3 && c.candidate_radius == 2 &&
            c.lookups_per_update == 9 && c.method == "retained", "export model configuration drift");
    require(c.entries <= std::numeric_limits<size_t>::max() - c.mutations,
            "corpus size overflow");
    require(c.dataset == "nonlinear_bytes" || c.dataset == "random_bytes" || c.dataset == "psl",
            "invalid export dataset");
}
struct ExportResult {
    size_t updates = 0, queries = 0, rebuilds = 0, uniform_certified = 0, hot_certified = 0;
    size_t validation_queries = 0, hot_selections = 0, uniform_hot_selections = 0;
    Digest mutation_digest, query_digest;
};
static ExportResult export_trace(const Config& c, std::ostream& out) {
    check_config(c);
    const auto trace = make_trace(c); // Generates exactly the original mutations and source digest.
    auto initial = materialize(trace, trace.initial);
    exactkeys::RetainedLearnedMembership model(initial, c.block_entries, c.max_key_bytes,
                                               c.degree, true, c.candidate_radius);
    const auto initial_source_memory = source_memory(initial);
    const auto initial_model_memory = model.memory();
    const auto initial_build_peak = model.construction_peak();
    initial.clear(); initial.shrink_to_fit();
    ExportResult result;
    auto state = trace.initial;
    IdSet live(state.size()), hot(state.size()), pending(state.size());
    for (size_t id = 0; id < state.size(); ++id) if (state[id]) live.add(id);
    std::vector<uint64_t> last_insert(state.size());
    std::deque<std::pair<uint64_t, size_t>> recent;
    std::vector<size_t> order(state.size()), ranks(state.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return exactkeys::learned_membership_detail::Compare(trace.corpus[a], trace.corpus[b]) < 0;
    });
    for (size_t rank = 0; rank < order.size(); ++rank) {
        ranks[order[rank]] = rank;
        if (rank) require(trace.corpus[order[rank - 1]] != trace.corpus[order[rank]], "duplicate ranked key");
    }
    auto validate_all = [&](uint64_t seq) {
        size_t certified = 0;
        for (size_t id = 0; id < state.size(); ++id) {
            const bool accepted = model.contains(trace.corpus[id], seq);
            ++result.validation_queries;
            require(!accepted || state[id], "false positive in exported trace validation");
            certified += accepted;
        }
        require(certified == model.certified_entries(), "certified population mismatch");
        return certified;
    };
    const size_t initial_certified = validate_all(0);
    out << std::setprecision(12) << "{\"type\":\"header\",\"schema_version\":1,\"config\":{";
#define EXPORT_CONFIG(x) out << "\"" #x "\":" << c.x << ',';
    EXPORT_CONFIG(entries) EXPORT_CONFIG(mutations) EXPORT_CONFIG(merge_every)
    EXPORT_CONFIG(block_entries) EXPORT_CONFIG(max_key_bytes) EXPORT_CONFIG(candidate_radius)
    EXPORT_CONFIG(lookups_per_update) EXPORT_CONFIG(seed) EXPORT_CONFIG(degree)
#undef EXPORT_CONFIG
    out << "\"dataset\":\"" << c.dataset << "\",\"method\":\"retained\",\"recent_window_mutations\":"
        << c.merge_every << ",\"hot_percent\":80},\"source_trace_fnv1a64\":\""
        << std::hex << trace.digest.n << std::dec
        << "\",\"semantics\":\"Q is an actual exact-positive model result; false means UNKNOWN. U then Q then R. R arrays are pre-rebuild. Query profiles are separate replay alternatives. No native disk I/O is performed.\"}\n";
    out << "{\"type\":\"keys\",\"keys\":[";
    for (size_t id = 0; id < trace.corpus.size(); ++id) {
        if (id) out << ',';
        out << "{\"id\":" << id << ",\"length\":" << trace.corpus[id].size()
            << ",\"rank\":" << ranks[id] << '}';
    }
    out << "]}\n{\"type\":\"initial\",\"live\":"; ids_json(out, live.sorted());
    out << ",\"model_requested_bytes\":" << initial_model_memory.requested
        << ",\"model_usable_bytes\":" << initial_model_memory.usable
        << ",\"build_peak_with_source_bytes\":" << initial_build_peak.requested + initial_source_memory.requested
        << ",\"certified\":" << initial_certified << "}\n";
    // RNGs are separate from make_trace and from each other. Adding a profile
    // cannot change mutations or the other profile's query identities.
    std::mt19937_64 uniform_rng(c.seed ^ 0x554e49464f524dULL);
    std::mt19937_64 hot_rng(c.seed ^ 0x484f545155455259ULL);
    auto query = [&](uint64_t seq, size_t id, bool hot_profile) {
        require(live.has(id) && state[id], "query selected a nonlive ID");
        const bool accepted = model.contains(trace.corpus[id], seq);
        require(!accepted || state[id], "false positive in exported query");
        ++result.queries;
        (hot_profile ? result.hot_certified : result.uniform_certified) += accepted;
        result.query_digest.number(seq); result.query_digest.number(hot_profile);
        result.query_digest.number(id); result.query_digest.number(accepted);
        out << "{\"type\":\"Q\",\"seq\":" << seq << ",\"profile\":\""
            << (hot_profile ? "recent_hot" : "uniform_live") << "\",\"id\":" << id
            << ",\"certified\":" << (accepted ? "true" : "false") << "}\n";
    };
    for (size_t i = 0; i < trace.mutations.size(); ++i) {
        const uint64_t seq = i + 1;
        const auto mutation = trace.mutations[i];
        require(bool(state[mutation.id]) != mutation.present, "mutation oracle mismatch");
        model.set(trace.corpus[mutation.id], mutation.present, seq);
        state[mutation.id] = mutation.present;
        if (mutation.present) {
            live.add(mutation.id); hot.add(mutation.id); pending.add(mutation.id);
            last_insert[mutation.id] = seq; recent.emplace_back(seq, mutation.id);
        } else {
            live.erase(mutation.id); hot.erase_if_present(mutation.id); pending.erase_if_present(mutation.id);
            require(!model.contains(trace.corpus[mutation.id], seq), "deleted key still certified");
            ++result.validation_queries;
        }
        while (!recent.empty() && seq - recent.front().first >= c.merge_every) {
            const auto expired = recent.front(); recent.pop_front();
            if (last_insert[expired.second] == expired.first) hot.erase_if_present(expired.second);
        }
        ++result.updates;
        result.mutation_digest.number(seq); result.mutation_digest.number(mutation.id);
        result.mutation_digest.bytes(trace.corpus[mutation.id]); result.mutation_digest.number(mutation.present);
        out << "{\"type\":\"U\",\"seq\":" << seq << ",\"id\":" << mutation.id
            << ",\"present\":" << (mutation.present ? "true" : "false") << "}\n";
        for (size_t j = 0; j < c.lookups_per_update; ++j) query(seq, live.choose(uniform_rng), false);
        for (size_t j = 0; j < c.lookups_per_update; ++j) {
            const bool use_hot = std::uniform_int_distribution<unsigned>(0, 99)(hot_rng) < 80 && hot.size();
            if (use_hot) ++result.hot_selections; else ++result.uniform_hot_selections;
            query(seq, (use_hot ? hot : live).choose(hot_rng), true);
        }
        if (seq % c.merge_every == 0 || seq == trace.mutations.size()) {
            const auto before_memory = model.memory();
            const size_t before_certified = validate_all(seq);
            const auto live_ids = live.sorted();
            std::vector<size_t> uncertified;
            for (size_t id : live_ids) if (!model.contains(trace.corpus[id], seq)) uncertified.push_back(id);
            require(uncertified.size() + before_certified == live_ids.size(), "uncertified population mismatch");
            const auto pending_ids = pending.sorted();
            const auto start = Clock::now();
            const auto current_keys = materialize(trace, state);
            const auto current_source_memory = source_memory(current_keys);
            model.rebuild(current_keys, seq);
            const double elapsed = seconds(start);
            const auto after_memory = model.memory();
            const size_t after_certified = validate_all(seq);
            ++result.rebuilds;
            out << "{\"type\":\"R\",\"seq\":" << seq << ",\"live\":"; ids_json(out, live_ids);
            out << ",\"uncertified\":"; ids_json(out, uncertified);
            out << ",\"pending_insert\":"; ids_json(out, pending_ids);
            out << ",\"model_requested_before\":" << before_memory.requested
                << ",\"model_requested_after\":" << after_memory.requested
                << ",\"model_usable_before\":" << before_memory.usable
                << ",\"model_usable_after\":" << after_memory.usable
                << ",\"certified_before\":" << before_certified << ",\"certified_after\":" << after_certified
                << ",\"rebuild_peak_with_source_bytes\":" << model.last_rebuild_peak().requested + current_source_memory.requested
                << ",\"rebuild_seconds\":" << elapsed << "}\n";
            pending.clear();
        }
    }
    require(state == trace.final, "export final state differs from original trace");
    require(result.queries == c.mutations * c.lookups_per_update * 2, "export query count mismatch");
    out << "{\"type\":\"summary\",\"status\":\"PASS\",\"updates\":" << result.updates
        << ",\"queries\":" << result.queries << ",\"rebuilds\":" << result.rebuilds
        << ",\"uniform_certified\":" << result.uniform_certified << ",\"hot_certified\":" << result.hot_certified
        << ",\"hot_selections\":" << result.hot_selections << ",\"uniform_hot_selections\":" << result.uniform_hot_selections
        << ",\"validation_queries\":" << result.validation_queries
        << ",\"false_positives\":0,\"correctness_errors\":0,\"source_trace_fnv1a64\":\""
        << std::hex << trace.digest.n << "\",\"mutation_fnv1a64\":\"" << result.mutation_digest.n
        << "\",\"export_query_fnv1a64\":\"" << result.query_digest.n << std::dec << "\"}\n";
    require(bool(out), "failed writing trace output");
    return result;
}
static void exporter_self_test() {
    IdSet ids(4); ids.add(0); ids.add(3); ids.erase(0);
    require(ids.size() == 1 && ids.has(3) && !ids.has(0), "ID set erase regression");
    ids.clear(); require(ids.size() == 0 && !ids.has(3), "ID set clear regression");
    Config fixture; fixture.entries = 32; fixture.mutations = 32;
    fixture.merge_every = 8; fixture.block_entries = 8; // Bounded correctness fixture only.
    std::ostringstream out;
    const auto result = export_trace(fixture, out);
    require(result.updates == 32 && result.queries == 576 && result.rebuilds == 4, "export fixture counts");
    require(result.hot_selections + result.uniform_hot_selections == 288, "export profile counts");
    const std::string text = out.str();
    require(size_t(std::count(text.begin(), text.end(), '\n')) == 616, "export JSONL record count");
    require(text.find("\"status\":\"PASS\"") != std::string::npos, "missing export summary");
}
} // namespace disk_trace

int main(int argc, char** argv) {
    try {
        Config c; bool self = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--self-test") { self = true; continue; }
            require(i + 1 < argc, "missing export argument value");
            const std::string value = argv[++i];
#define EXPORT_ARG(flag, field) if (arg == flag) { c.field = std::stoull(value); continue; }
            EXPORT_ARG("--entries", entries) EXPORT_ARG("--mutations", mutations)
            EXPORT_ARG("--merge-every", merge_every) EXPORT_ARG("--block-entries", block_entries)
            EXPORT_ARG("--max-key-bytes", max_key_bytes) EXPORT_ARG("--candidate-radius", candidate_radius)
            EXPORT_ARG("--lookups-per-update", lookups_per_update) EXPORT_ARG("--seed", seed)
            EXPORT_ARG("--degree", degree)
#undef EXPORT_ARG
            if (arg == "--dataset") c.dataset = value;
            else if (arg == "--corpus") c.corpus = value;
            else if (arg == "--output") c.output = value;
            else if (arg == "--method") c.method = value;
            else throw std::invalid_argument("unknown export argument: " + arg);
        }
        if (self) {
            RunLearnedSelfTests(); RunRetainedLearnedSelfTests(); disk_trace::exporter_self_test();
            std::cout << "SELF_TEST_PASS\n"; return 0;
        }
        disk_trace::check_config(c);
        if (c.output.empty()) disk_trace::export_trace(c, std::cout);
        else {
            std::ofstream output(c.output);
            require(bool(output), "cannot open trace output");
            disk_trace::export_trace(c, output);
            output.close(); require(bool(output), "cannot close trace output");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n'; return 1;
    }
}
