#include "database.h"
#include "physical_run_files.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

namespace axiom {
struct IoSchedulerTestPeer {
    static size_t RegisteredCount() {
        auto& scheduler = IoScheduler::Instance();
        std::lock_guard<std::mutex> lock(scheduler.pr_registration_mutex_);
        size_t count = 0;
        for (auto* owner = scheduler.pr_pipelines_; owner; owner = owner->next_) {
            if (!owner->immutable_sets_ || !owner->tier_pct_)
                throw std::runtime_error("database pressure registration lacks its gauges");
            ++count;
        }
        return count;
    }
    static bool Registered() {
        return RegisteredCount() != 0;
    }
    static bool Unregistered() {
        return RegisteredCount() == 0;
    }
};
} // namespace axiom

namespace {
namespace fs = std::filesystem;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
class QuietLogger final : public axiom::Logger {
public:
    QuietLogger() : Logger(axiom::LogLevel::Info) {}
private:
    axiom::Status Write(axiom::LogLevel, std::string_view, std::string_view) override {
        return {};
    }
};
axiom::DatabaseConfig Fixture(const std::string& path) {
    // Native geometric correctness fixture, separate from public rolling
    // defaults and the representative benchmark configuration.
    axiom::DatabaseConfig config;
    config.data_directory = path;
    config.logger = std::make_shared<QuietLogger>();
    config.disable_wal = true;
    config.size_tiered = true;
    config.rolling_bottom = false;
    config.k_l0 = 2;
    config.k_general = 4;
    config.l0_max_generations = 2;
    config.num_memtables = 2;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 64u << 10;
    config.memtable_expected_entry_bytes = 40;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 2;
    // Exercise unwinding of the already-created, RAII-joined sort pool.
    config.num_flush_sort_threads = 2;
    config.num_compaction_threads = 2;
    config.merge_partitions = 1;
    config.trlmap_bit_space_power = 12;
    config.trlmap_lookahead_bits = 8;
    config.trlmap_widen_fill_ratio = 0.0;
    config.malloc_trim_interval_ms = 0;
    return config;
}
std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "cannot read fixture " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Write(const fs::path& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(bool(output), "cannot write fixture " + path.string());
}
using Files = std::map<std::string, std::string>;
Files Snapshot(const fs::path& root) {
    Files result;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file())
            result.emplace(entry.path().lexically_relative(root).string(), Read(entry.path()));
    }
    return result;
}
std::string Token(const std::string& original, const std::string& name,
                  const std::string& replacement) {
    auto record = original;
    const auto start = record.find(name + '=');
    Require(start != std::string::npos, "missing fixture layout field " + name);
    const auto end = record.find_first_of(" \n", start);
    record.replace(start, end - start, replacement);
    return record;
}
void Reject(const axiom::DatabaseConfig& config, std::errc expected) {
    const auto before = Snapshot(config.data_directory);
    const auto registered_before = axiom::IoSchedulerTestPeer::RegisteredCount();
    std::unique_ptr<axiom::Database> output;
    std::error_code caught;
    try {
        output = std::make_unique<axiom::Database>(config);
    } catch (const std::system_error& error) {
        caught = error.code();
    }
    Require(caught == expected && !output, "layout open did not report expected failure: " + caught.message());
    if (expected == std::errc::illegal_byte_sequence)
        Require(axiom::Status::FromError(caught).IsCorruption(), "native error lost corruption classification");
    Require(axiom::IoSchedulerTestPeer::RegisteredCount() == registered_before,
            "failed construction leaked its gauges or removed a live database's registration");
    Require(Snapshot(config.data_directory) == before, "failed construction changed durable files");
}
void Run(const std::string& path) {
    const auto config = Fixture(path);
    const std::vector<uint8_t> key{'a', 'n', 'c', 'h', 'o', 'r'};
    const std::vector<uint8_t> value{'v', 'a', 'l', 'u', 'e'};
    {
        axiom::Database database(config);
        Require(axiom::IoSchedulerTestPeer::Registered(), "successful construction lost pressure registration");
        Require(!database.Put(key.data(), key.size(), value.data(), value.size()), "fixture Put failed");
        database.ForceFlush();
        database.Shutdown();
    }
    Require(axiom::IoSchedulerTestPeer::Unregistered(), "healthy destruction retained pressure registration");
    const fs::path layout = fs::path(path) / "layout.meta";
    const auto original = Read(layout);
    Require(original.find("format=geometric-front-v2") == 0, "wrong fixture layout mode");
    bool committed = false;
    for (const auto& entry : fs::directory_iterator(path))
        committed |= entry.path().extension() == ".marker";
    Require(committed, "fixture has no committed run");

    const std::vector<std::pair<std::string, std::vector<std::string>>> invalid{
        {"active_graded", {"", "0", "2", "-3", "+3", "3junk", "18446744073709551615", "18446744073709551616"}},
        {"guard_source_max_seq", {"", "-1", "+1", "1junk", "18446744073709551616"}},
        {"horizon_keff", {"", "-1", "+0", "65", "4294967296", "0junk", "18446744073709551616"}},
        {"leaf_capacity", {"", "-1", "+1", "1junk", "18446744073709551616"}},
    };
    for (const auto& [name, values] : invalid) {
        for (const auto& encoded : values) {
            Write(layout, Token(original, name, name + '=' + encoded));
            Reject(config, std::errc::illegal_byte_sequence);
        }
    }
    for (const std::string name : {"guard_source_max_seq", "horizon_keff", "leaf_capacity"}) {
        Write(layout, Token(original, name, "unexpected=0"));
        Reject(config, std::errc::illegal_byte_sequence);
    }
    Write(layout, "");
    Reject(config, std::errc::illegal_byte_sequence);
    {
        // A second database must keep its registration across another owner's
        // constructor failure. Keep its storage in a separate fixture directory.
        axiom::Database survivor(Fixture(path + "/survivor"));
        Require(axiom::IoSchedulerTestPeer::RegisteredCount() == 1,
                "surviving database did not register its gauges");
        Reject(config, std::errc::illegal_byte_sequence);
        Require(!survivor.Put(key.data(), key.size(), value.data(), value.size()),
                "failed open disturbed the live database");
        survivor.Shutdown();
    }
    Require(axiom::IoSchedulerTestPeer::Unregistered(), "survivor close retained pressure gauges");
    fs::remove_all(path + "/survivor");
    fs::remove(layout);
    Reject(config, std::errc::illegal_byte_sequence);

    // Configuration incompatibility remains distinct from corrupt integers.
    Write(layout, original);
    auto incompatible = config;
    ++incompatible.k_l0;
    Reject(incompatible, std::errc::invalid_argument);
    incompatible = config;
    incompatible.size_tiered = false;
    incompatible.abort_on_invariant_violation = true;
    Reject(incompatible, std::errc::invalid_argument);

    // Exhaustion comes from a syntactically valid committed marker, after
    // the governor has borrowed Database. It is a reported open failure even
    // with diagnostic aborts enabled; repeated rejection must join that
    // governor before callback state/member ownership is released.
    fs::path marker_path;
    std::optional<axiom::RunMarkerIdentity> marker;
    for (const auto& entry : fs::directory_iterator(path)) {
        if (auto parsed = axiom::ParseRunMarker(entry.path().filename().string())) {
            Require(!marker, "sequence fixture has multiple committed markers");
            marker = parsed; marker_path = entry.path();
        }
    }
    Require(marker.has_value(), "sequence fixture has no committed marker");
    const fs::path exhausted = fs::path(path) / axiom::RunMarkerName(
        marker->bucket, marker->min_seq, UINT64_MAX, marker->file_number);
    fs::rename(marker_path, exhausted);
    auto diagnostic = config;
    diagnostic.abort_on_invariant_violation = true;
    for (unsigned attempt = 0; attempt != 3; ++attempt)
        Reject(diagnostic, std::errc::value_too_large);
    fs::rename(exhausted, marker_path);
    {
        axiom::Database database(config);
        Require(axiom::IoSchedulerTestPeer::Registered(), "restored open lost pressure registration");
        std::vector<uint8_t> actual;
        std::error_code error;
        Require(database.Get(key.data(), key.size(), actual, error) && !error && actual == value,
                "restored layout failed to recover original data");
        database.Shutdown();
    }
    Require(axiom::IoSchedulerTestPeer::Unregistered(), "restored close retained pressure registration");
}
} // namespace

int main() {
    char pattern[] = "/tmp/axiom-layout-corruption-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 1;
    const std::string path(directory);
    try {
        Run(path);
        fs::remove_all(path);
        std::cout << "PASS geometric layout corruption and constructor cleanup\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        fs::remove_all(path);
        return 1;
    }
}
