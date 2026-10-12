#include "range_tombstone_codec.h"

#define XXH_INLINE_ALL
#include "xxhash.h"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Check(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
axiom::Slice Bytes(const std::vector<uint8_t>& bytes) {
    return {bytes.data(), bytes.size()};
}
void Store(std::vector<uint8_t>& bytes, size_t offset, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (i * 8));
}
void Checksum(std::vector<uint8_t>& bytes) {
    Store(bytes, bytes.size() - 8, XXH3_64bits(bytes.data(), bytes.size() - 8));
}
std::vector<uint8_t> Payload(const std::vector<uint8_t>& base, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> result(base.begin(), base.begin() + 32);
    result.insert(result.end(), payload.begin(), payload.end());
    result.resize(result.size() + 8);
    Store(result, 16, 1);
    Store(result, 24, payload.size());
    Checksum(result);
    return result;
}

void RoundTrip() {
    const std::string long_begin(127, 'k'), long_end(128, 'k');
    const std::string binary_begin("\0\xff", 2), binary_end("\xff\0", 2);
    const std::vector<axiom::RangeTombstoneView> markers{
        {"", "a", 0}, {"a", "z", 127}, {"a", "m", 128},
        {long_begin, long_end, 16384}, {binary_begin, binary_end, axiom::kMaxRecordSequence}};
    axiom::RangeTombstoneIndex index;
    Check(axiom::RangeTombstoneIndex::Build(markers, SIZE_MAX, &index));
    std::vector<uint8_t> bytes;
    Check(axiom::EncodeRangeTombstones(index, SIZE_MAX, &bytes));
    const auto original = bytes;
    Require(axiom::EncodeRangeTombstones(index, bytes.size() - 1, &bytes).IsBusy() && bytes == original,
            "encoding refusal modified the prior image");
    axiom::RangeTombstoneIndex decoded;
    const size_t admission = index.RequestedBytes() + markers.size() * sizeof(axiom::RangeTombstoneView);
    Require(axiom::DecodeRangeTombstones(Bytes(bytes), admission - 1, &decoded).IsBusy() && decoded.empty(),
            "decode exceeded descriptor/endpoint admission");
    Check(axiom::DecodeRangeTombstones(Bytes(bytes), admission, &decoded));
    Require(decoded.size() == index.size(), "sidecar changed marker count");
    for (size_t i = 0; i < index.size(); ++i) {
        const auto expected = *index.Entry(i), actual = *decoded.Entry(i);
        Require(expected.begin.compare(actual.begin) == 0 && expected.end.compare(actual.end) == 0 &&
                expected.sequence == actual.sequence, "sidecar changed marker bytes or sequence");
    }
    std::vector<uint8_t> repeated;
    Check(axiom::EncodeRangeTombstones(decoded, SIZE_MAX, &repeated));
    Require(repeated == original, "sidecar encoding is not canonical");
    std::fill(bytes.begin(), bytes.end(), 0);
    Require(decoded.CoveringSequence("", 1) == std::optional<uint64_t>{0} &&
            decoded.CoveringSequence("b", 129) == std::optional<uint64_t>{128},
            "decoded index retained borrowed file storage");

    axiom::RangeTombstoneIndex empty;
    Check(axiom::EncodeRangeTombstones(empty, SIZE_MAX, &bytes));
    Require(bytes.size() == 40, "empty sidecar has unexpected geometry");
    Check(axiom::DecodeRangeTombstones(Bytes(bytes), sizeof(empty), &decoded));
    Require(decoded.empty(), "empty sidecar retained markers");
    Require(axiom::EncodeRangeTombstones(index, SIZE_MAX,
                static_cast<std::vector<uint8_t>*>(nullptr)).IsInvalidArgument() &&
            axiom::EncodeRangeTombstones(index, SIZE_MAX,
                static_cast<axiom::RangeTombstoneBytes*>(nullptr)).IsInvalidArgument() &&
            axiom::DecodeRangeTombstones(Bytes(bytes), SIZE_MAX, nullptr).IsInvalidArgument(),
            "missing codec output was accepted");
}

void Corruption() {
    axiom::RangeTombstoneIndex source, preserved;
    Check(axiom::RangeTombstoneIndex::Build({{"", "z", 9}}, SIZE_MAX, &source));
    Check(axiom::RangeTombstoneIndex::Build({{"a", "z", 777}}, SIZE_MAX, &preserved));
    std::vector<uint8_t> encoded;
    Check(axiom::EncodeRangeTombstones(source, SIZE_MAX, &encoded));
    Require(encoded.size() == 44 && encoded[16] == 1 && encoded[24] == 4 &&
            encoded[32] == 0 && encoded[33] == 1 && encoded[34] == 'z' && encoded[35] == 9,
            "portable header/record layout changed");
    const auto reject = [&](axiom::Slice bytes) {
        Require(axiom::DecodeRangeTombstones(bytes, SIZE_MAX, &preserved).IsCorruption(),
                "malformed sidecar was accepted");
        Require(preserved.CoveringSequence("b") == std::optional<uint64_t>{777},
                "corrupt sidecar replaced prior coverage");
    };
    for (size_t cut = 0; cut < encoded.size(); ++cut) reject({encoded.data(), cut});
    for (size_t offset = 0; offset < encoded.size(); ++offset) {
        auto bad = encoded;
        bad[offset] ^= 1;
        reject(Bytes(bad));
    }
    reject({nullptr, 40});
    // Recompute the checksum to test structure independently of byte integrity.
    for (size_t offset : {size_t{8}, size_t{12}, size_t{16}, size_t{24}}) {
        auto bad = encoded;
        ++bad[offset];
        Checksum(bad);
        reject(Bytes(bad));
    }
    for (const auto& payload : std::vector<std::vector<uint8_t>>{
            {0x80, 0, 1, 'z', 9}, // Noncanonical begin length.
            {1, 'z', 1, 'a', 9}, // Reversed endpoints.
            {1, 'a', 1, 'a', 9}, // Empty interval.
            {0, 1, 'z', 9, 0},   // Trailing payload.
            {0, 5, 'z', 9},      // Endpoint crosses payload/checksum boundary.
            {0, 1, 'z', 0x80}}) {// Truncated sequence varint.
        const auto bad = Payload(encoded, payload);
        reject(Bytes(bad));
    }
    std::vector<uint8_t> payload{0, 1, 'z'};
    uint8_t varint[10];
    const size_t length = axiom::EncodeVarint64(varint, sizeof(varint), axiom::kMaxRecordSequence + 1);
    payload.insert(payload.end(), varint, varint + length);
    auto bad = Payload(encoded, payload);
    reject(Bytes(bad));
    payload.assign(12, 0xff);
    bad = Payload(encoded, payload);
    reject(Bytes(bad));
}
} // namespace

int main() {
    try {
        RoundTrip();
        Corruption();
        std::cout << "PASS range-sidecar round trips, admission and corruption rejection\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
