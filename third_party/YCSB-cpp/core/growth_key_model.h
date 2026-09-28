#ifndef YCSB_C_GROWTH_KEY_MODEL_H_
#define YCSB_C_GROWTH_KEY_MODEL_H_
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace axiom_bench::mixgraph {
// Synthetic extension, not a published MixGraph key-size model. Identity is
// the full (rank, suffix) prefix; hash-selected length/padding never encodes it.
// Initial keys have suffix0, new inserts arrivalID+1. Thus keys are immutable,
// injective and bytewise ordered even when their lengths differ.
struct GrowthKey {
  static constexpr std::array<unsigned, 6> kLengths{16, 24, 40, 72, 136, 256};
  static uint64_t Mix(uint64_t x) {
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27; x *= 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
  }
  static unsigned Length(uint64_t seed, uint64_t rank, uint64_t suffix = 0) {
    const unsigned bucket = Mix(seed ^ Mix(rank + 0x9e3779b97f4a7c15ULL) ^
                               Mix(suffix + 0xd1b54a32d192ed03ULL)) & 63;
    return kLengths[bucket < 32 ? 0 : bucket < 48 ? 1 : bucket < 56 ? 2 :
                    bucket < 60 ? 3 : bucket < 62 ? 4 : 5];
  }
  static uint64_t InsertSuffix(uint64_t arrival_id) {
    if (arrival_id == UINT64_MAX) throw std::overflow_error("growth insert identity overflow");
    return arrival_id + 1;
  }
  static std::string Key(uint64_t seed, uint64_t rank, uint64_t suffix = 0) {
    std::string key(Length(seed, rank, suffix), '\0');
    for (unsigned i = 0; i < 8; ++i) {
      key[i] = char(rank >> (56 - 8*i));
      key[8+i] = char(suffix >> (56 - 8*i));
    }
    uint64_t word = Mix(seed ^ rank ^ Mix(suffix));
    for (size_t i = 16; i < key.size(); ++i) {
      if (!(i & 7)) word = Mix(word + 0x9e3779b97f4a7c15ULL);
      key[i] = char(word >> (8 * (i & 7)));
    }
    return key;
  }
};
}
#endif
