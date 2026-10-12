#include "snapshot_engine.h"
#include <cstdlib>
#include <unistd.h>

namespace {
constexpr uint64_t kRecords = 1000000000;
constexpr uint64_t kFirst = kRecords / 3;
constexpr uint64_t kEnd = kFirst + kRecords / 10;

bool Covered(uint64_t row) { return row >= kFirst && row < kEnd; }
bool Live(uint64_t row) { return !Covered(row) && (row % 10 != 0 || row % 7 != 0); }
uint64_t Expected(uint64_t row, bool reverse) {
    if (Covered(row)) row = reverse ? kFirst - 1 : kEnd;
    while (!Live(row)) row = reverse ? row - 1 : row + 1;
    return row;
}
void ExpectedValue(uint64_t row, std::vector<uint8_t>& value) {
    Value(Encode(0, row), value);
    if (row % 10 == 0) for (auto& byte : value) byte ^= uint8_t{2 * 53};
}
}

int main(int argc, char** argv) {
    std::cout.rdbuf(std::cerr.rdbuf()); // Keep JSON separate from engine logging.
    try {
        std::string path, profile_lock;
        bool check_config = false;
        for (int i = 1; i < argc; i += 2) {
            Require(i + 1 < argc, "option value missing");
            const std::string name = argv[i], value = argv[i + 1];
            if (name == "--db") path = value;
            else if (name == "--profile-lock") profile_lock = value;
            else if (name == "--check-config") {
                Require(value == "0" || value == "1", "invalid check-config");
                check_config = value == "1";
            } else throw std::runtime_error("unknown option " + name);
        }
        Require(!path.empty() && !profile_lock.empty(), "existing database and profile lock required");
        auto settings = SnapshotEngine::BuildSettings(path, 16, 637534208, true);
        settings.create_if_missing = false;
        const auto engine_config = SnapshotEngine::Configuration(settings);
        std::ifstream file(profile_lock);
        Require(bool(file), "configuration lock unavailable");
        const auto lock = Json::parse(file);
        Require(lock.at("profile") == "validated-production-v1" &&
                lock.at("engines").at("axiom") == engine_config, "effective configuration drift");
        Json environment = Json::object();
        for (char** item = environ; *item; ++item) {
            const std::string entry = *item;
            const auto separator = entry.find('=');
            const auto name = entry.substr(0, separator);
            if (name.rfind("AXIOM_", 0) == 0 || name == "MALLOC_ARENA_MAX" ||
                name == "LD_PRELOAD" || name == "MALLOC_CONF" || name == "LC_ALL" || name == "TZ")
                environment[name] = entry.substr(separator + 1);
        }
        Require(environment == lock.at("environment").at("axiom"), "effective environment drift");
        Json config = {{"event", "config"}, {"driver", "snapshot-range-probe-v1"},
            {"profile", "validated-production-v1"}, {"engine_config", engine_config},
            {"db", path}, {"records", kRecords}, {"read_callers", 1},
            {"data_version", 2}, {"operations", "Get and bidirectional iterator reads only"},
            {"historical_snapshot_pins_survive_reopen", false}};
        config.update(engine_config); Emit(config);
        if (check_config) return 0;

        // Refuse an empty/missing logical database before Database can create
        // anything. Mount replays the raw catalog; this is a normal reopen,
        // with the unchanged background-maintenance policy, not a raw RO open.
        {
            axiom::storage::Mount mount(path, settings.storage);
            const auto stats = mount.stats();
            Require(stats.capacity_bytes == 2199023255552ULL && stats.logical_bytes > 0,
                    "expected existing first-2-TiB raw pool");
            Require(axiom::storage::fs::is_directory(path), "existing logical database missing");
            size_t markers = 0;
            for (const auto& entry : axiom::storage::fs::directory_iterator(path))
                if (entry.path().filename().string().rfind("bucket-", 0) == 0 &&
                    entry.path().extension() == ".marker") ++markers;
            Require(markers > 0, "existing database has no committed runs");
            Emit({{"event", "existing_database"}, {"markers", markers}, {"logical_bytes", stats.logical_bytes}});
        }
        const uint64_t open_begin = Ns();
        Emit({{"event", "phase_start"}, {"phase", "reopen"}});
        auto db = std::make_unique<SnapshotEngine>(path, settings);
        Emit({{"event", "phase"}, {"phase", "reopen"}, {"seconds", (Ns() - open_begin) / 1e9}});
        const std::array<uint64_t, 12> targets{0, kFirst - 1, kFirst, kFirst + 1,
            kFirst + 1000000, (kFirst + kEnd) / 2, kEnd - 1000000,
            kEnd - 1, kEnd, kEnd + 1, kRecords / 2, kRecords - 1};
        std::vector<uint8_t> expected(128), actual;
        for (const auto target : targets) {
            const auto key = Encode(0, target);
            const auto status = db->Get({}, Slice(key), &actual);
            Require(status.ok() == Live(target) && (status.ok() || status.IsNotFound()), "point presence mismatch");
            if (status.ok()) {
                ExpectedValue(target, expected);
                Require(actual == expected, "point value mismatch");
            } else Require(actual.empty(), "deleted point has bytes");
        }
        uint64_t checks = 0;
        for (bool reverse : {false, true}) for (const auto target : targets) {
            Emit({{"event", "phase_start"}, {"phase", "seek"}, {"reverse", reverse}, {"target", target}});
            auto iterator = db->NewIterator({});
            const auto before = db->GetScanStats();
            const auto begin = Ns();
            const auto key = Encode(0, target);
            if (reverse) iterator->SeekForPrev(Slice(key)); else iterator->Seek(Slice(key));
            const auto after_seek = Ns();
            const auto seek_stats = db->GetScanStats();
            uint64_t row = Expected(target, reverse), visited = 0;
            for (; visited < 16; ++visited) {
                if (row >= kRecords) {
                    Require(!iterator->Valid(), "iterator should be outside database bounds");
                    break;
                }
                const auto expected_key = Encode(0, row);
                Require(iterator->Valid() && iterator->key().compare(Slice(expected_key)) == 0, "iterator key mismatch");
                ExpectedValue(row, expected);
                Require(iterator->value().compare({expected.data(), expected.size()}) == 0, "iterator value mismatch");
                if ((reverse && row == 1) || (!reverse && row == kRecords - 1)) {
                    if (reverse) iterator->Prev(); else iterator->Next();
                    Require(!iterator->Valid(), "iterator did not stop at database boundary");
                    ++visited; break;
                }
                if (visited != 15) {
                    row = Expected(reverse ? row - 1 : row + 1, reverse);
                    if (reverse) iterator->Prev(); else iterator->Next();
                }
            }
            Check(iterator->status());
            const auto after = db->GetScanStats();
            const auto runs = after.runs_consulted - before.runs_consulted;
            const auto decoded = after.pages_decoded - before.pages_decoded;
            const auto pages = after.pages_read - before.pages_read;
            Emit({{"event", "seek"}, {"reverse", reverse}, {"target", target}, {"first", Expected(target, reverse)},
                {"seek_us", (after_seek - begin) / 1000.0}, {"window_us", (Ns() - begin) / 1000.0},
                {"rows", visited}, {"runs_consulted", runs}, {"pages_decoded", decoded},
                {"seek_pages_decoded", seek_stats.pages_decoded - before.pages_decoded},
                {"pages_read", pages}});
            Require(decoded <= 16 * (runs + 1) + 64, "seek consumed the deleted interval");
            Require(pages <= 16 * (runs + 1) + 64, "seek read the deleted interval");
            ++checks;
        }
        Emit({{"event", "resources"}, {"resources", db->Resources()}});
        const auto close_begin = Ns();
        db.reset();
        Emit({{"event", "phase"}, {"phase", "close"}, {"seconds", (Ns() - close_begin) / 1e9}});
        Emit({{"event", "complete"}, {"status", "PASS"}, {"point_checks", targets.size()}, {"seek_checks", checks}});
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}}); return 1;
    }
}
