#ifndef TEST_TRLMAP_SERIALIZE_H
#define TEST_TRLMAP_SERIALIZE_H

#include <cstdint>
#include <optional>

namespace axiom {

void RunTRLMapSerializeTests(std::optional<uint64_t> seed = std::nullopt);
void RunTRLMapSerializeTwoChunkTests(std::optional<uint64_t> seed = std::nullopt);

// Persistence (replay) test. Optional params use defaults: bit_space_power=16, num_elements=26215, lookahead_bits=3.
void RunTRLMapReplayTests(
    std::optional<uint64_t> seed = std::nullopt,
    std::optional<int> bit_space_power = std::nullopt,
    std::optional<size_t> num_elements = std::nullopt,
    std::optional<int> lookahead_bits = std::nullopt,
    bool nocleanup = false);

// Continuation-bit distribution test for TRLMap chunks.
// Optional params default: bit_space_power=16, num_elements=bitSpaceSize/10, lookahead_bits=3, value_bits=6.
void RunTRLMapContinuationStatsTests(
    std::optional<uint64_t> seed = std::nullopt,
    std::optional<int> bit_space_power = std::nullopt,
    std::optional<size_t> num_elements = std::nullopt,
    std::optional<int> lookahead_bits = std::nullopt,
    std::optional<int> value_bits = std::nullopt);

}

#endif
