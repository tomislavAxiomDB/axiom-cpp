//
//  utils.h
//  YCSB-C
//
//  Created by Jinglei Ren on 12/5/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//  Modifications Copyright 2023 Chengye YU <yuchengye2013 AT outlook.com>.
//

#ifndef YCSB_C_UTILS_H_
#define YCSB_C_UTILS_H_

#include <algorithm>
#include <cstdint>
#include <exception>
#include <random>
#include <locale>

#if defined(_MSC_VER)
#if _MSC_VER >= 1911
#define MAYBE_UNUSED [[maybe_unused]]
#else
#define MAYBE_UNUSED
#endif
#elif defined(__GNUC__)
#define MAYBE_UNUSED __attribute__ ((unused))
#endif

namespace ycsbc {

namespace utils {

const uint64_t kFNVOffsetBasis64 = 0xCBF29CE484222325ull;
const uint64_t kFNVPrime64 = 1099511628211ull;

inline uint64_t FNVHash64(uint64_t val) {
  uint64_t hash = kFNVOffsetBasis64;

  for (int i = 0; i < 8; i++) {
    uint64_t octet = val & 0x00ff;
    val = val >> 8;

    hash = hash ^ octet;
    hash = hash * kFNVPrime64;
  }
  return hash;
}

inline uint64_t Hash(uint64_t val) { return FNVHash64(val); }

inline std::minstd_rand &ThreadLocalIntEngine() {
  static thread_local std::random_device rd;
  static thread_local std::minstd_rand rn(rd());
  return rn;
}

inline std::minstd_rand &ThreadLocalDoubleEngine() {
  static thread_local std::random_device rd;
  static thread_local std::minstd_rand rn(rd());
  return rn;
}

inline std::mt19937_64 &ThreadLocalUniformEngine() {
  static thread_local std::mt19937_64 rn(std::random_device{}());
  return rn;
}

// Opt-in deterministic client streams. Static workloads retain random seeds.
// Seed every generator family, not only the operation-selection generator.
inline void SeedThreadLocalRandom(uint64_t seed) {
  ThreadLocalIntEngine().seed(FNVHash64(seed ^ 0x243f6a8885a308d3ULL));
  ThreadLocalDoubleEngine().seed(FNVHash64(seed ^ 0x13198a2e03707344ULL));
  ThreadLocalUniformEngine().seed(FNVHash64(seed ^ 0xa4093822299f31d0ULL));
}

inline uint32_t ThreadLocalRandomInt() {
  return ThreadLocalIntEngine()();
}

inline double ThreadLocalRandomDouble() {
  static thread_local std::uniform_real_distribution<double> uniform(0.0, 1.0);
  return uniform(ThreadLocalDoubleEngine());
}

///
/// Returns an ASCII code that can be printed to desplay
///
inline char RandomPrintChar() {
  return rand() % 94 + 33;
}

class Exception : public std::exception {
 public:
  Exception(const std::string &message) : message_(message) { }
  const char* what() const noexcept {
    return message_.c_str();
  }
 private:
  std::string message_;
};

inline bool StrToBool(std::string str) {
  std::transform(str.begin(), str.end(), str.begin(), ::tolower);
  if (str == "true" || str == "1") {
    return true;
  } else if (str == "false" || str == "0") {
    return false;
  } else {
    throw Exception("Invalid bool string: " + str);
  }
}

inline std::string Trim(const std::string &str) {
  auto front = std::find_if_not(str.begin(), str.end(), [](int c){ return std::isspace(c); });
  return std::string(front, std::find_if_not(str.rbegin(), std::string::const_reverse_iterator(front),
      [](int c){ return std::isspace(c); }).base());
}

} // utils

} // ycsbc

#endif // YCSB_C_UTILS_H_
