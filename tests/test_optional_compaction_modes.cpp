#include "database.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Mode = axiom::OptionalCompactionMode;
namespace fs = std::filesystem;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
struct Environment {
    std::optional<std::string> previous;
    Environment() {
        if (const char* value = std::getenv("AXIOM_OPTIONAL_COMPACTION_MODE")) previous = value;
        ::unsetenv("AXIOM_OPTIONAL_COMPACTION_MODE");
    }
    ~Environment() {
        if (previous) ::setenv("AXIOM_OPTIONAL_COMPACTION_MODE", previous->c_str(), 1);
        else ::unsetenv("AXIOM_OPTIONAL_COMPACTION_MODE");
    }
};
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (unsigned i = 0; i < 8; ++i) { key[7-i] = n; n >>= 8; }
    return key;
}
axiom::DatabaseConfig Config(const fs::path& path, Mode mode) {
    axiom::DatabaseConfig c;
    c.data_directory = path.string(); c.optional_compaction_mode = mode;
    c.size_tiered = true; c.rolling_bottom = true; c.k_l0 = 2; c.k_general = 8;
    c.l0_max_generations = 2; c.disable_wal = true;
    c.num_memtables = 1; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 64u << 10; c.memtable_expected_entry_bytes = 192;
    c.memtable_pipeline_budget_bytes = 8u << 20; c.resident_pipeline_budget_bytes = 96u << 20;
    c.num_flush_threads = 1; c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 2; c.merge_partitions = 4;
    c.trlmap_bit_space_power = 20; c.trlmap_lookahead_bits = 10;
    c.trlmap_widen_fill_ratio = 0; c.trlmap_governor_fill_target = 0;
    c.malloc_trim_interval_ms = 0; c.fold_idle_ms = 0;
    return c;
}
using Model = std::map<uint64_t, std::vector<uint8_t>>;
void Check(axiom::Database& db, const Model& model) {
    for (const auto& [n, expected] : model) {
        const auto key = Key(n); std::vector<uint8_t> value; std::error_code ec;
        Require(db.Get(key.data(), key.size(), value, ec) && !ec && value == expected,
                "mode switch lost point content");
    }
    const auto first = Key(0); std::error_code ec;
    std::vector<axiom::Database::ScanRecord> rows;
    Require(db.Scan(first.data(), first.size(), model.size()+1, rows, ec) && !ec &&
                rows.size() == model.size(), "mode switch changed scan cardinality");
    size_t i = 0;
    for (const auto& [n, expected] : model) {
        const auto key = Key(n);
        Require(rows[i].key == std::vector<uint8_t>(key.begin(), key.end()) &&
                rows[i].value == expected, "mode switch changed scan order/version");
        ++i;
    }
}
} // namespace

int main() {
    try {
        Environment environment;
        for (const char* invalid : {"", "PACE", "paced ", "1", "legacy,paced"}) {
            bool refused = false;
            try { (void)axiom::ParseOptionalCompactionMode(invalid); }
            catch (const std::invalid_argument&) { refused = true; }
            Require(refused, "unknown mode accepted");
        }
        Require(axiom::ParseOptionalCompactionMode("legacy") == Mode::kLegacy &&
                axiom::ParseOptionalCompactionMode("paced") == Mode::kPaced, "mode parser");
        std::string pattern = (fs::temp_directory_path()/"axiom-modes-XXXXXX").string();
        Require(::mkdtemp(pattern.data()) != nullptr, "mkdtemp");
        const fs::path root(pattern);
        auto invalid = Config(root/"invalid", static_cast<Mode>(99));
        bool refused = false;
        try { axiom::Database db(invalid); }
        catch (const std::invalid_argument&) { refused = true; }
        Require(refused && !fs::exists(root/"invalid"), "invalid enum touched storage");
        ::setenv("AXIOM_OPTIONAL_COMPACTION_MODE", "unknown", 1);
        refused = false;
        try { axiom::Database db(Config(root/"invalid-env", Mode::kLegacy)); }
        catch (const std::invalid_argument&) { refused = true; }
        Require(refused && !fs::exists(root/"invalid-env"), "invalid environment touched storage");
        ::unsetenv("AXIOM_OPTIONAL_COMPACTION_MODE");
        Model model;
        const Mode modes[] = {Mode::kLegacy, Mode::kPaced, Mode::kLegacy};
        for (unsigned stage = 0; stage < 3; ++stage) {
            auto config = Config(root/"database", modes[stage]);
            if (stage == 1) { // Explicit override of the per-instance default.
                config.optional_compaction_mode = Mode::kLegacy;
                ::setenv("AXIOM_OPTIONAL_COMPACTION_MODE", "paced", 1);
            }
            axiom::Database db(config);
            Require(db.GetConfig().optional_compaction_mode == modes[stage], "mode not applied to database");
            ::unsetenv("AXIOM_OPTIONAL_COMPACTION_MODE");
            Require(db.GetConfig().optional_compaction_mode == modes[stage], "mode was not frozen at open");
            Check(db, model);
            for (uint64_t n = 0; n < 4096 + stage * 1024; ++n) {
                auto key = Key(n);
                std::vector<uint8_t> value(40 + ((n + stage * 17) % 993), static_cast<uint8_t>(stage + n));
                Require(!db.Put(key.data(), key.size(), value.data(), value.size()), "mode Put");
                model[n] = std::move(value);
            }
            db.ForceFlush(); Check(db, model); db.Shutdown();
            Require(db.GetMemtablePipelineStats().current_reserved_bytes == 0, "mode leaked pipeline reservation");
        }
        { axiom::Database db(Config(root/"database", Mode::kPaced)); Check(db, model); db.Shutdown(); }
        fs::remove_all(root); // Only this invocation's validated private fixture.
        std::cout << "optional modes: parsing, frozen selection, growth/shrink, scans, cross-mode reopen PASS\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
