// Seeded complete-file corruption checks through the actual production readers.
#include "support/model_fixture.h"
#include "bucket_metadata.h"
#include "column_family_registry.h"
#include "options_file.h"
#include "wal_frame.h"
#include <fcntl.h>
#include <iomanip>
#include <sstream>

namespace {
namespace io = axiom::storage;
namespace frame = axiom::wal_frame;
using Bytes = std::vector<uint8_t>;
constexpr size_t kRangeFixtureBytes = 4096; // Existing range-codec fixture.
struct Fd { int fd; ~Fd() { if (fd >= 0) io::close(fd); } };
Bytes ReadFile(const std::string& path) {
    Fd file{io::open(path.c_str(), O_RDONLY)}; Require(file.fd >= 0, "open input " + path);
    struct stat st{}; Require(io::fstat(file.fd, &st) == 0 && st.st_size >= 0, "stat input");
    Bytes result(static_cast<size_t>(st.st_size));
    for (size_t at = 0; at < result.size();) {
        const auto got = io::pread(file.fd, result.data() + at, result.size() - at, at);
        if (got < 0 && errno == EINTR) continue;
        Require(got > 0, "read input"); at += static_cast<size_t>(got);
    }
    return result;
}
void WriteFile(const std::string& path, const Bytes& bytes) {
    Fd file{io::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644)};
    Require(file.fd >= 0, "open output " + path);
    for (size_t at = 0; at < bytes.size();) {
        const auto wrote = io::write(file.fd, bytes.data() + at, bytes.size() - at);
        if (wrote < 0 && errno == EINTR) continue;
        const int error = errno;
        Require(wrote > 0, "write output " + path + ": " + std::strerror(error));
        at += static_cast<size_t>(wrote);
    }
    // Persist each replacement before the next mutation. Pool truncation keeps
    // retired extents until the catalog change is durable and descriptors close.
    Require(io::fsync(file.fd) == 0, "persist input fixture " + path);
}
void Rehash(Bytes& bytes, bool runmeta) {
    Require(bytes.size() >= 8, "checksum fixture too short");
    uint64_t checksum = UINT64_C(1469598103934665603);
    if (runmeta) for (size_t i = 0; i < bytes.size() - 8; ++i) {
        checksum ^= bytes[i]; checksum *= UINT64_C(1099511628211);
    }
    else checksum = frame::Checksum(bytes.data(), bytes.size() - 8);
    frame::Store64(bytes.data() + bytes.size() - 8, checksum);
}
Bytes Damage(const Bytes& original, std::mt19937_64& random, size_t mode) {
    Require(!original.empty(), "empty golden file");
    auto changed = original;
    if (mode % 2 == 0) changed.resize(random() % original.size());
    else changed[random() % changed.size()] ^= uint8_t(1u << (random() % 8));
    return changed;
}
Json RegistryState(const axiom::ColumnFamilyRegistry& registry) {
    Json entries = Json::array();
    for (const auto& e : registry.entries) entries.push_back({e.id, int(e.state), e.name,
        e.merge_operator, e.compaction_filter, e.ttl_seconds});
    return {{"next_id", registry.next_id}, {"entries", entries}};
}
void Registry(const std::string& directory, std::mt19937_64& random, size_t count) {
    axiom::ColumnFamilyRegistry registry(directory); Ok(registry.Open(true, false));
    using State = axiom::ColumnFamilyRegistry::State;
    registry.entries.push_back({1, State::kLive, "alpha", "append", "filter", 60});
    registry.entries.push_back({2, State::kDropped, "beta", {}, {}, 0}); registry.next_id = 3;
    Ok(registry.Persist()); const auto expected = RegistryState(registry);
    const auto path = directory + "/CFREGISTRY"; const auto original = ReadFile(path);
    for (size_t i = 0; i < count; ++i) {
        auto bytes = Damage(original, random, i);
        if (i % 3 == 2) {
            bytes = original;
            frame::Store64(bytes.data() + 16, UINT64_MAX - random() % 32);
            Rehash(bytes, false);
        }
        WriteFile(path, bytes);
        const auto status = registry.Open(false, false);
        Require(status.IsCorruption(), "damaged registry accepted: " + status.ToString());
        Require(RegistryState(registry) == expected, "failed registry read changed previous output");
        Require(ReadFile(path) == bytes, "registry reader changed input");
    }
    WriteFile(path, original); Ok(registry.Open(false, false));
    Require(RegistryState(registry) == expected, "restored registry differs");
}
std::string Digest(const Json& value) {
    const auto bytes = value.dump(); std::ostringstream text;
    text << std::hex << std::setw(16) << std::setfill('0') << frame::Checksum(bytes.data(), bytes.size());
    return text.str();
}
void Options(const std::string& directory, std::mt19937_64& random, size_t count) {
    const auto options = Fixture(true, std::make_shared<Append>());
    Ok(axiom::PersistOptions(directory, options));
    std::string name; Ok(axiom::CurrentOptionsFile(directory, &name));
    const auto path = directory + '/' + name; const auto original = ReadFile(path);
    const auto golden = Json::parse(original);
    for (size_t i = 0; i < count; ++i) {
        auto bytes = Damage(original, random, i);
        bool structural = i % 3 == 2;
        if (structural) {
            auto envelope = golden;
            envelope["options"][i % 2 ? "memtable_shards" : "k_l0"] = -1;
            envelope["checksum"] = Digest(envelope.at("options"));
            const auto text = envelope.dump(); bytes.assign(text.begin(), text.end());
        }
        WriteFile(path, bytes);
        auto loaded = options;
        const auto status = axiom::LoadOptions(directory, &loaded);
        if (status.ok()) {
            Require(!structural && Json::parse(bytes) == golden, "changed options accepted");
        } else Require(status.IsCorruption(), "unexpected options error: " + status.ToString());
        Require(loaded.memory_budget_bytes == options.memory_budget_bytes &&
                loaded.memtable_shards == options.memtable_shards && loaded.k_l0 == options.k_l0,
                "invalid options partially published");
        Require(ReadFile(path) == bytes, "options reader changed input");
    }
    WriteFile(path, original);
    auto loaded = options; Ok(axiom::LoadOptions(directory, &loaded));
    // The pointer file is validated separately, including embedded NUL/newline.
    const auto current = directory + "/CURRENT_OPTIONS"; const auto pointer = ReadFile(current);
    for (const auto& text : {std::string{}, std::string("OPTIONS-0\n"), std::string("../OPTIONS-1\n"),
                            std::string("OPTIONS-1\0junk\n", 15), std::string("OPTIONS-1\n\n")}) {
        const Bytes bytes(text.begin(), text.end()); WriteFile(current, bytes);
        Require(axiom::LoadOptions(directory, &loaded).IsCorruption(), "invalid options pointer accepted");
        Require(ReadFile(current) == bytes, "options pointer modified");
    }
    WriteFile(current, pointer);
}
void Metadata(const std::string& directory, std::mt19937_64& random, size_t count) {
    axiom::RangeTombstoneIndex index;
    Ok(axiom::RangeTombstoneIndex::Build({{"", "b", 10}, {"a", "z", 12}, {"a", "c", 14}},
                                       kRangeFixtureBytes, &index));
    axiom::BucketMetadata golden; golden.bucket_id = "bucket-7"; golden.bucket_number = 7;
    golden.record_format = 2; golden.record_base_seq = 0; golden.record_max_seq = 100;
    Ok(axiom::RangeTombstoneImage::Create(std::move(index), kRangeFixtureBytes, &golden.range_tombstones));
    Require(!golden.save_runmeta_atomic(directory), "create run metadata");
    std::ostringstream sidecar;
    sidecar << directory << "/bucket-7.rdel-" << std::hex << std::setfill('0') << std::setw(16)
            << golden.range_tombstones->checksum();
    for (const bool ranges : {false, true}) {
        const auto path = ranges ? sidecar.str() : directory + "/bucket-7.rmeta";
        const auto original = ReadFile(path);
        axiom::BucketMetadata loaded;
        Require(!loaded.load_from_disk(directory, "bucket-7"), "read golden metadata");
        const auto previous = loaded.range_tombstones;
        for (size_t i = 0; i < count; ++i) {
            auto bytes = Damage(original, random, i);
            if (i % 3 == 2) {
                bytes = original;
                const size_t field = ranges ? 16 : size_t{24} + 8 * ((i / 3) % 5);
                // Include counts inside the old format-wide limit that cannot
                // possibly fit this file, not only UINT64_MAX overflows.
                const uint64_t claim = !ranges && i % 2 ?
                    (field == 56 ? uint64_t{1} << 20 : uint64_t{1} << 32) : UINT64_MAX - random() % 32;
                frame::Store64(bytes.data() + field, claim);
                Rehash(bytes, !ranges);
            }
            WriteFile(path, bytes);
            const auto error = loaded.load_from_disk(directory, "bucket-7");
            Require(error == std::errc::illegal_byte_sequence,
                    "invalid metadata or sidecar did not report corruption: " + error.message());
            Require(loaded.range_tombstones == previous && loaded.record_max_seq == 100 &&
                    loaded.bucket_id == "bucket-7", "failed metadata read changed live output");
            if (ranges) {
                auto decoded = previous;
                Require(axiom::RangeTombstoneImage::Decode({bytes.data(), bytes.size()}, kRangeFixtureBytes,
                            &decoded).IsCorruption(), "invalid sidecar decoded");
                Require(decoded == previous, "failed sidecar decoder changed existing owner");
            }
            Require(ReadFile(path) == bytes, "metadata reader changed input");
        }
        WriteFile(path, original);
        Require(!loaded.load_from_disk(directory, "bucket-7"), "restored metadata refused");
        Require(loaded.range_tombstones->SameReference(*golden.range_tombstones), "restored range reference differs");
    }
}
void AppendFrame(Bytes& bytes, const axiom::WriteBatch& batch, uint64_t sequence) {
    const auto header = frame::Header(frame::kBatchMagic, batch.ByteSize(), sequence);
    bytes.insert(bytes.end(), header.begin(), header.end());
    const auto data = batch.Data(); bytes.insert(bytes.end(), data.data(), data.data() + data.size());
    const auto at = bytes.size(); bytes.resize(at + frame::kTrailer);
    frame::Store64(bytes.data() + at, frame::Checksum(data.data(), data.size()));
}
void Wal(const std::string& directory, std::mt19937_64& random, size_t count, size_t value_bytes) {
    const auto path = directory + "/input.wal";
    for (size_t i = 0; i < count; ++i) {
        axiom::WriteBatch first, second;
        std::string value(random() % (value_bytes + 1), '\0');
        for (auto& byte : value) byte = static_cast<char>(random());
        Ok(first.Put(std::string("first\0key", 9), value)); Ok(first.Delete("gone"));
        Ok(second.Put("second", value)); Ok(second.Merge("merged", value));
        Bytes original(frame::kPage, 0);
        const auto header = frame::Header(frame::kFileMagic, frame::kPage, 0);
        std::copy(header.begin(), header.end(), original.begin());
        AppendFrame(original, first, 1);
        original.resize((original.size() + frame::kPage - 1) / frame::kPage * frame::kPage, 0);
        const auto boundary = original.size(); AppendFrame(original, second, 3);
        const auto maximum = std::max(first.ByteSize(), second.ByteSize());
        const auto read = [&](const Bytes& bytes, bool tolerant, size_t expected, bool corrupt) {
            WriteFile(path, bytes); size_t seen = 0; bool refused = false;
            try {
                const auto result = frame::Read(path, maximum, [&](uint64_t seq, const axiom::WriteBatch& batch) {
                    Require(seen < 2 && seq == (seen == 0 ? 1u : 3u), "invalid WAL sequence/callback count");
                    const auto want = seen == 0 ? first.Data() : second.Data();
                    Require(batch.Data().ToString() == want.ToString(), "partial or changed WAL batch applied"); ++seen;
                }, tolerant);
                Require(result.frames == seen && result.valid_bytes <= bytes.size(), "invalid WAL result boundaries");
                Require(seen == expected, "WAL lost a complete prefix or applied an incomplete frame");
            } catch (const std::system_error& error) {
                Require(error.code() == std::errc::illegal_byte_sequence, "unexpected WAL I/O error"); refused = true;
            }
            Require(refused == corrupt, "WAL corruption policy mismatch");
            Require(seen == expected, "WAL callbacks differ from the permitted prefix");
            Require(ReadFile(path) == bytes, "WAL reader modified input");
        };
        read(original, false, 2, false);
        auto bytes = original; bytes.resize(boundary + random() % (original.size() - boundary));
        read(bytes, false, 1, false); read(bytes, true, 1, false);
        bytes = original; bytes[boundary + frame::kHeader + random() % second.ByteSize()] ^= 1;
        read(bytes, false, 1, true); read(bytes, true, 1, false);
        bytes = original; bytes[frame::kPage + frame::kHeader + random() % first.ByteSize()] ^= 1;
        read(bytes, true, 0, true); // A later valid frame forbids tail salvage.
        bytes = original;
        const auto oversized = frame::Header(frame::kBatchMagic, UINT64_MAX - random() % 32, 3);
        std::copy(oversized.begin(), oversized.end(), bytes.begin() + boundary);
        read(bytes, true, 1, true); // Valid checksum does not authorize allocation from disk length.
    }
}
} // namespace

int main(int argc, char** argv) {
    std::filesystem::path root;
    Json state;
    try {
        Require(argc == 6, "usage: test_file_input_model ROOT SEED CASES_PER_FORMAT VALUE_BYTES directory|pool");
        root = argv[1]; const auto seed = std::stoull(argv[2]), count = std::stoull(argv[3]);
        const auto value_bytes = std::stoull(argv[4]); const std::string backend = argv[5];
        Require(count > 0 && value_bytes > 0 && (backend == "directory" || backend == "pool"), "invalid dimensions");
        Require(!std::filesystem::exists(root), "output root must be fresh");
        std::filesystem::create_directories(root);
        state = {{"state", "RUNNING"}, {"seed", seed}, {"cases_per_format", count}, {"backend", backend}, {"value_bytes", value_bytes}};
        Save(root / "status.json", state);
        const auto directory = (root / "db").string(); io::Options storage;
        if (backend == "pool") {
            storage = {io::Backend::PrewrittenFile, (root / "pool.bin").string()};
            io::CreatePrewrittenFile(storage.path, 256ull << 20);
        }
        io::Mount mount(directory, storage);
        io::fs::create_directories(directory);
        std::mt19937_64 random(seed);
        const auto phase = [&](const char* name) { state["phase"] = name; Save(root / "status.json", state); std::cout << name << std::endl; };
        phase("registry"); Registry(directory, random, count);
        phase("options"); Options(directory, random, count);
        phase("metadata-and-range-sidecar"); Metadata(directory, random, count);
        phase("wal"); Wal(directory, random, count, value_bytes);
        state["state"] = "PASS";
        state["scope"] = "Seeded complete-file input checks, five formats, production readers and both WAL tail policies; not exhaustive format/version coverage or full DB-open recovery.";
        Save(root / "status.json", state); std::cout << state.dump() << std::endl; return 0;
    } catch (const std::exception& error) {
        state["state"] = "FAILED"; state["error"] = error.what();
        if (!root.empty() && std::filesystem::exists(root)) Save(root / "status.json", state);
        std::cerr << state.dump() << std::endl; return 1;
    }
}
