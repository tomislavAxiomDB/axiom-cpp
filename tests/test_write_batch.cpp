#include "axiom/write_batch.h"
#include "memtable.h"

#include <iostream>
#include <random>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {
using Operation = std::tuple<axiom::WriteBatch::Type, uint32_t, std::string, std::string>;
struct Collector : axiom::WriteBatch::Handler {
    std::vector<Operation> records;
    axiom::Status Record(axiom::WriteBatch::Type type, uint32_t family,
                         axiom::Slice key, axiom::Slice value) override {
        records.emplace_back(type, family, key.ToString(), value.ToString());
        return {};
    }
};
void Require(bool good, const char* reason) {
    if (!good) throw std::runtime_error(reason);
}
void Equal(const axiom::WriteBatch& batch, const std::vector<Operation>& expected) {
    Collector found;
    Require(batch.Iterate(found).ok() && found.records == expected && batch.Count() == expected.size(),
            "batch operation order or bytes changed");
}

void SequenceOffsets() {
    axiom::Memtable table(1u << 20, 64);
    const uint8_t key = 'k', old_value = 'a', new_value = 'b';
    Require(table.Put(&key, 1, &old_value, 1, 0) == axiom::Memtable::PutResult::kInserted &&
            table.Put(&key, 1, &new_value, 1, 2) == axiom::Memtable::PutResult::kInserted &&
            table.Put(&key, 1, nullptr, 0, 3, axiom::RecordType::kDelete) ==
                axiom::Memtable::PutResult::kInserted, "relative batch records failed");
    table.SetSequenceBaseForPublication(1000);
    std::vector<uint8_t> value;
    uint64_t sequence = 0;
    axiom::RecordType type = axiom::RecordType::kPut;
    Require(table.GetWithSeq(&key, 1, value, sequence, &type) && sequence == 1003 &&
            type == axiom::RecordType::kDelete, "latest batch record lost its sequence base");
    Require(!table.GetAtSequence(&key, 1, 999, value, sequence, &type),
            "batch record visible before its sequence range");
    Require(table.GetAtSequence(&key, 1, 1001, value, sequence, &type) &&
            sequence == 1000 && value == std::vector<uint8_t>{old_value},
            "historical batch lookup used a relative sequence");
    Require(table.GetAtSequence(&key, 1, 1002, value, sequence, &type) &&
            sequence == 1002 && value == std::vector<uint8_t>{new_value},
            "historical batch version was omitted");
    const auto range = table.GetSequenceRange();
    Require(range && range->first == 1000 && range->second == 1003,
            "batch range used relative sequences");
    const auto latest = table.SnapshotSorted();
    Require(latest.size() == 1 && latest.Sequence(latest.front()) == 1003,
            "flush snapshot lost its sequence base");
    const auto history = table.SnapshotSortedWithHistory(axiom::VersionRetention({1001, 1003}));
    Require(history.size() == 3 && history.Sequence(history[0]) == 1003 &&
            history.Sequence(history[1]) == 1002 && history.Sequence(history[2]) == 1000,
            "history retention compared relative sequences with global boundaries");
    table.Reset(1u << 20, 64);
    Require(table.SequenceBase() == 0 && !table.GetSequenceRange(),
            "recycled memtable retained a batch sequence base");
}
}  // namespace

int main() {
    try {
        SequenceOffsets();
        using Type = axiom::WriteBatch::Type;
        axiom::WriteBatch batch;
        std::vector<Operation> expected;
        std::mt19937_64 random(713);
        // Duplicate and empty keys, embedded zeroes, all operation types,
        // length-varint boundaries and family ids must survive unchanged.
        for (size_t i = 0; i < 300; ++i) {
            std::string key(i % 5, '\0');
            for (char& c : key) c = static_cast<char>(random());
            std::string value(i == 16 ? 16384 : random() % 260, '\0');
            for (char& c : value) c = static_cast<char>(random());
            const auto type = static_cast<Type>(1 + i % 4);
            const uint32_t family = i % 3 == 0 ? UINT32_MAX : static_cast<uint32_t>(i);
            axiom::Status status;
            switch (type) {
            case Type::kPut: status = batch.Put(key, value, family); break;
            case Type::kDelete: value.clear(); status = batch.Delete(key, family); break;
            case Type::kDeleteRange: value = key + '\0'; status = batch.DeleteRange(key, value, family); break;
            case Type::kMerge: status = batch.Merge(key, value, family); break;
            }
            Require(status.ok(), "batch append failed");
            expected.emplace_back(type, family, key, value);
        }
        Equal(batch, expected);
        const std::string encoded = batch.Data().ToString();
        axiom::WriteBatch decoded;
        Require(decoded.SetContents(encoded).ok(), "batch round trip failed");
        Equal(decoded, expected);
        for (size_t length = 0; length < encoded.size(); ++length) {
            Require(decoded.SetContents({encoded.data(), length}).IsCorruption(),
                    "accepted truncated batch");
            Require(decoded.Data().view() == encoded, "failed decode changed committed contents");
        }
        for (size_t offset : {size_t{0}, size_t{7}, size_t{8}, size_t{12}}) {
            std::string bad = encoded;
            bad[offset] = static_cast<char>(0xff);
            Require(decoded.SetContents(bad).IsCorruption(), "accepted invalid header/count/type");
        }
        Require(decoded.SetContents(encoded + '\0').IsCorruption(), "accepted trailing batch bytes");
        Require(batch.DeleteRange("z", "a").IsInvalidArgument() &&
                    batch.DeleteRange("a", "a").IsInvalidArgument() &&
                    batch.Put({nullptr, 1}, "v").IsInvalidArgument(),
                "accepted invalid append arguments");
        Require(batch.Data().view() == encoded, "rejected append changed batch");

        axiom::WriteBatch moved(std::move(decoded));
        Equal(moved, expected);
        Equal(decoded, {});
        Require(decoded.Put("x", "").ok(), "moved-from batch is unusable");
        Require(moved.SetContents(moved.Data()).ok(), "self decoding failed");
        Require(moved.Put(moved.Data(), moved.Data()).ok(), "self-referential append failed");
        expected.emplace_back(Type::kPut, 0, encoded, encoded);
        Equal(moved, expected);
        moved.Clear();
        Equal(moved, {});
        Require(moved.SetContents(moved.Data()).ok(), "empty batch encoding failed");
        std::cout << "PASS WriteBatch order, binary round trip, malformed inputs and ownership\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
