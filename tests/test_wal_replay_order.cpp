#include "axiom/db.h"
#include "column_family_registry.h"
#include "wal_frame.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>

// Replay order across WAL files. WAL files are named wal-<id>.wal without
// padding and open collects retained logs in directory order, which is
// unspecified (and lexical on the pool: wal-10 before wal-9). Each replayed
// batch keeps its original sequence numbers, so recovery must return the
// version with the highest sequence regardless of the order files are visited.
namespace {
namespace fs = std::filesystem;
namespace frame = axiom::wal_frame;
using Bytes = std::vector<uint8_t>;

void Check(bool value, const std::string& message) {
    if (!value) { std::cerr << "FAIL " << message << std::endl; throw std::runtime_error(message); }
}
void Ok(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
void Store(const fs::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Check(out.good(), "write test WAL");
}
Bytes Log(const axiom::WriteBatch& batch, uint64_t first) {
    Bytes bytes(frame::kPage, 0);
    const auto file = frame::Header(frame::kFileMagic, frame::kPage, 0);
    std::copy(file.begin(), file.end(), bytes.begin());
    const auto header = frame::Header(frame::kBatchMagic, batch.ByteSize(), first);
    bytes.insert(bytes.end(), header.begin(), header.end());
    const auto data = batch.Data();
    bytes.insert(bytes.end(), data.data(), data.data() + data.size());
    std::array<uint8_t, 8> checksum{};
    frame::Store64(checksum.data(), frame::Checksum(data.data(), data.size()));
    bytes.insert(bytes.end(), checksum.begin(), checksum.end());
    bytes.resize((bytes.size() + frame::kPage - 1) / frame::kPage * frame::kPage, 0);
    return bytes;
}
Bytes Frames(const std::vector<axiom::WriteBatch>& batches, uint64_t first) {
    Bytes bytes(frame::kPage, 0);
    const auto file = frame::Header(frame::kFileMagic, frame::kPage, 0);
    std::copy(file.begin(), file.end(), bytes.begin());
    for (const auto& batch : batches) {
        const auto header = frame::Header(frame::kBatchMagic, batch.ByteSize(), first);
        bytes.insert(bytes.end(), header.begin(), header.end());
        const auto data = batch.Data();
        bytes.insert(bytes.end(), data.data(), data.data() + data.size());
        std::array<uint8_t, 8> checksum{};
        frame::Store64(checksum.data(), frame::Checksum(data.data(), data.size()));
        bytes.insert(bytes.end(), checksum.begin(), checksum.end());
        first += batch.Count();
    }
    bytes.resize((bytes.size() + frame::kPage - 1) / frame::kPage * frame::kPage, 0);
    return bytes;
}
axiom::Options Options() {
    axiom::Options options;
    options.memory_budget_bytes = 8u << 20; options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    return options;
}
std::string Value(axiom::DB& db, const std::string& key) {
    std::vector<uint8_t> got;
    const auto status = db.Get({}, key, &got);
    if (!status.ok()) throw std::runtime_error("Get(" + key + "): " + status.ToString());
    return {got.begin(), got.end()};
}

// Two retained logs hold versions of the same keys. The log that the
// directory lists first is given the newer sequences, so a replay that trusts
// visiting order instead of sequence order recovers the older values.
void NewerLogListedFirst(const fs::path& path, const std::string& older_name, const std::string& newer_name) {
    // A real database first: open refuses a nonempty directory without one.
    // Planted logs continue the sequence where the clean close left it, as a
    // crash's retained logs would.
    uint64_t probe = 0;
    {
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path.string(), &db));
        Ok(db->Put({}, "probe", "p"));
        std::vector<uint8_t> got; Ok(db->GetWithSeq({}, "probe", &got, &probe));
        Ok(db->Close());
    }
    Store(path / older_name, Bytes(frame::kPage, 0));
    Store(path / newer_name, Bytes(frame::kPage, 0));
    std::vector<std::string> listed;
    for (const auto& entry : fs::directory_iterator(path)) {
        const auto name = entry.path().filename().string();
        if (name == older_name || name == newer_name) listed.push_back(name);
    }
    Check(listed.size() == 2, "two logs listed");
    const std::string first_listed = listed[0], second_listed = listed[1];

    const uint64_t kBase = probe + 1;
    // Logs hold engine keys: the public layer prefixes each user key with its
    // family id before the batch reaches the WAL.
    const auto engine = [](const std::string& key) { return axiom::ColumnFamilyRegistry::Prefix(0) + key; };
    axiom::WriteBatch older, newer;
    Ok(older.Put(engine("same"), "older")); Ok(older.Put(engine("only-older"), "o"));
    Ok(newer.Put(engine("same"), "newer")); Ok(newer.Put(engine("only-newer"), "n"));
    Store(path / second_listed, Log(older, kBase));
    Store(path / first_listed, Log(newer, kBase + older.Count()));

    for (unsigned open = 0; open != 2; ++open) {
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path.string(), &db));
        std::cerr << "open " << open << " probe=" << Value(*db, "probe") << '\n';
        Check(Value(*db, "only-older") == "o" && Value(*db, "only-newer") == "n", "replayed records missing");
        Check(Value(*db, "same") == "newer",
              "open " + std::to_string(open) + " recovered the older version; newer sequences were in " +
              first_listed + ", visited before " + second_listed);
        Ok(db->Close());
    }
    std::cout << "PASS newer log " << first_listed << " listed before " << second_listed << '\n';
}

// Each log holds several memtables of data, so replaying the newer log first
// switches memtables mid-replay and the older versions land in later memtables
// and runs than the newer ones.
void NewerLogFirstAcrossMemtables(const fs::path& path) {
    uint64_t probe = 0;
    {
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path.string(), &db));
        Ok(db->Put({}, "probe", "p"));
        std::vector<uint8_t> got; Ok(db->GetWithSeq({}, "probe", &got, &probe));
        Ok(db->Close());
    }
    const std::string older_name = "wal-9.wal", newer_name = "wal-10.wal";
    Store(path / older_name, Bytes(frame::kPage, 0));
    Store(path / newer_name, Bytes(frame::kPage, 0));
    std::vector<std::string> listed;
    for (const auto& entry : fs::directory_iterator(path)) {
        const auto name = entry.path().filename().string();
        if (name == older_name || name == newer_name) listed.push_back(name);
    }
    Check(listed.size() == 2, "two logs listed");
    constexpr unsigned kKeys = 6000, kPerBatch = 200;
    const std::string pad(100, 'x');
    const auto build = [&](const std::string& tag) {
        std::vector<axiom::WriteBatch> batches(kKeys / kPerBatch);
        for (unsigned i = 0; i != kKeys; ++i)
            Ok(batches[i / kPerBatch].Put(axiom::ColumnFamilyRegistry::Prefix(0) + "k-" + std::to_string(i), tag + pad));
        return batches;
    };
    const uint64_t base = probe + 1;
    Store(path / listed[1], Frames(build("older"), base));
    Store(path / listed[0], Frames(build("newer"), base + kKeys));
    for (unsigned open = 0; open != 2; ++open) {
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path.string(), &db));
        unsigned stale = 0;
        for (unsigned i = 0; i != kKeys; ++i)
            stale += Value(*db, "k-" + std::to_string(i)) != "newer" + pad;
        Check(stale == 0, "open " + std::to_string(open) + ": " + std::to_string(stale) + " of " +
              std::to_string(kKeys) + " keys recovered the older version (" + listed[0] + " visited first)");
        Ok(db->Close());
    }
    std::cout << "PASS " << kKeys << " keys across memtables, newer log " << listed[0] << " listed first\n";
}
}

int main() {
    const auto root = fs::temp_directory_path() / ("axiom-wal-replay-order-" + std::to_string(::getpid()));
    try {
        fs::create_directories(root);
        NewerLogListedFirst(root / "digits", "wal-9.wal", "wal-10.wal");
        NewerLogListedFirst(root / "same-width", "wal-2.wal", "wal-3.wal");
        NewerLogFirstAcrossMemtables(root / "across-memtables");
        fs::remove_all(root);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
