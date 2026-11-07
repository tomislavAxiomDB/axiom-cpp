#include "range_tombstone_codec.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace {
void Check(bool ok) { if (!ok) std::abort(); }
void Store64(uint8_t* out, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) out[i] = uint8_t(value >> (8 * i));
}
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    std::vector<uint8_t> bytes(data + (size != 0), data + size);
    if (size && data[0] % 2 && bytes.size() >= 40)
        Store64(bytes.data() + bytes.size() - 8, XXH3_64bits(bytes.data(), bytes.size() - 8));
    const auto original = bytes;
    // Derive room for decoded views/indexes from supplied bytes, rather than
    // trusting the encoded count. This is a test workspace, not engine tuning.
    const size_t workspace = bytes.size() * (sizeof(axiom::RangeTombstoneView) + sizeof(axiom::RangeTombstoneIndex)) + 1;
    axiom::RangeTombstoneImage::Ptr output;
    const auto status = axiom::RangeTombstoneImage::Decode({bytes.data(), bytes.size()}, workspace, &output);
    Check(bytes == original && (status.ok() || status.IsCorruption() || status.IsBusy()));
    if (!status.ok()) { Check(!output); return 0; }
    axiom::RangeTombstoneIndex decoded;
    Check(axiom::DecodeRangeTombstones({bytes.data(), bytes.size()}, workspace, &decoded).ok());
    std::vector<uint8_t> encoded;
    Check(axiom::EncodeRangeTombstones(decoded, bytes.size(), &encoded).ok() && encoded == bytes);
    if (output) Check(output->count() == decoded.size() && output->encoded_bytes() == bytes.size());
    else Check(decoded.empty());
    // A failed replacement must preserve an already accepted immutable image.
    auto previous = output;
    bytes.back() ^= 1;
    Check(axiom::RangeTombstoneImage::Decode({bytes.data(), bytes.size()}, workspace, &output).IsCorruption() && output == previous);
    return 0;
}
