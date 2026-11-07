#include "axiom/backup.h"
#include "axiom/db.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // Existing bounded correctness geometry, separate from benchmark profiles.
    axiom::Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 2;
    options.compaction_threads = 2; options.k_l0 = 2; options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
std::string Read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    Require(file.is_open(), "cannot read fixture: " + path.string());
    std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    Require(!file.bad(), "fixture read failed: " + path.string());
    return bytes;
}
void Write(const fs::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    Require(bool(file), "cannot write fixture: " + path.string());
}
void Corrupt(const fs::path& path) {
    auto bytes = Read(path);
    Require(!bytes.empty(), "cannot corrupt empty fixture");
    bytes.back() ^= 1;
    Write(path, bytes);
}
void Metadata(const fs::path& path, const std::string& identity,
              const std::string& server_identity) {
    Require(Read(path / "IDENTITY") == identity, "database identity changed in copy");
    if (server_identity.empty()) {
        Require(!fs::exists(path / "SERVER_IDENTITY"), "copy invented server ownership");
    } else {
        Require(Read(path / "SERVER_IDENTITY") == server_identity, "copy lost or changed server ownership");
    }
}
void OpenCopy(const fs::path& path, const std::string& identity,
              const std::string& server_identity) {
    Ok(axiom::Checkpoint::Verify(path.string()));
    Metadata(path, identity, server_identity);
    auto options = Fixture(); options.create_if_missing = false;
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, path.string(), &db));
    std::vector<uint8_t> value;
    Ok(db->Get({}, "anchor", &value));
    Require(std::string(value.begin(), value.end()) == "value", "copied data changed");
    Ok(db->Close()); db.reset();
    Metadata(path, identity, server_identity);
}
void RoundTrip(const fs::path& root, bool server_owned) {
    const auto source = root / "db";
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), source.string(), &db));
    Ok(db->Put({}, "anchor", "value"));
    const auto identity = Read(source / "IDENTITY");
    Require(identity.size() == 33, "database identity missing");
    // The engine treats the server record as opaque, immutable control bytes.
    // Its server-specific parser is tested by the server/session fixtures.
    const auto server_identity = server_owned ?
        "server-owner-fixture\ndatabase=" + identity + "owner=0123456789abcdef\n" : std::string{};
    if (server_owned) Write(source / "SERVER_IDENTITY", server_identity);

    const auto checkpoint = root / "checkpoint";
    Ok(db->CreateCheckpoint(checkpoint.string()));
    OpenCopy(checkpoint, identity, server_identity);

    std::unique_ptr<axiom::BackupEngine> backup;
    Ok(axiom::BackupEngine::Open((root / "repo").string(), &backup));
    axiom::BackupCreateInfo info;
    Ok(backup->CreateNewBackup(*db, &info));
    Ok(backup->VerifyBackup(info.backup.id));
    const auto backup_path = root / "repo" / "backups" / std::to_string(info.backup.id);
    Metadata(backup_path, identity, server_identity);
    const auto restored = root / "restored";
    Ok(backup->RestoreDBFromBackup(info.backup.id, restored.string()));
    OpenCopy(restored, identity, server_identity);
    Ok(backup->VerifyBackup(info.backup.id));

    if (server_owned) {
        const auto corrupt = root / "corrupt-checkpoint";
        Ok(db->CreateCheckpoint(corrupt.string()));
        Corrupt(corrupt / "SERVER_IDENTITY");
        Require(axiom::Checkpoint::Verify(corrupt.string()).IsCorruption(),
                "checkpoint accepted corrupt server ownership");
        auto existing = Fixture(); existing.create_if_missing = false;
        std::unique_ptr<axiom::DB> rejected;

        Corrupt(backup_path / "SERVER_IDENTITY");
        Require(backup->VerifyBackup(info.backup.id).IsCorruption(),
                "backup accepted corrupt server ownership");
        const auto failed = root / "failed-restore";
        Require(backup->RestoreDBFromBackup(info.backup.id, failed.string()).IsCorruption(),
                "restore accepted corrupt server ownership");
        Require(axiom::Checkpoint::Verify(failed.string()).code() == axiom::Status::Code::kIncomplete,
                "corrupt ownership restore was sealed");
        Require(!axiom::DB::Open(existing, failed.string(), &rejected).ok() && !rejected,
                "incomplete ownership restore opened");
        // Controls must be private copies: corruption in one artifact cannot
        // affect the source or a separately restored database.
        Metadata(restored, identity, server_identity);
        Metadata(checkpoint, identity, server_identity);
    }
    Metadata(source, identity, server_identity);
    Ok(db->Close());
}
}

int main() {
    char pattern[] = "/tmp/axiom-server-metadata-XXXXXX";
    const auto* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        RoundTrip(root / "ordinary", false);
        RoundTrip(root / "server", true);
        fs::remove_all(root);
        std::cout << "PASS optional server ownership, checkpoint/backup/restore identity and corruption rejection\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
