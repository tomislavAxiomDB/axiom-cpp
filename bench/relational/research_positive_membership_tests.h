#pragma once

#include "research_positive_membership.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

// Serial protocol fixtures: these exercise publication interleavings explicitly.
// They do not qualify a concurrent implementation or Axiom's MVCC integration.
namespace positive_membership_test_detail {

inline void require(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error("positive membership: " + message);
}

template <class Exception, class Function>
inline void require_throws(Function function, const std::string& message) {
  try {
    function();
  } catch (const Exception&) {
    return;
  }
  throw std::runtime_error("positive membership: " + message);
}

inline uint64_t next_random(uint64_t& state) {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

inline uint64_t population(const std::vector<uint8_t>& state) {
  uint64_t result = 0;
  for (uint8_t present : state) result += present != 0;
  return result;
}

inline void check_memory(const positive::Certificate& certificate,
                         uint64_t domain, bool bitmap) {
  const auto memory = certificate.memory();
  require(memory.requested >= sizeof(positive::Certificate),
          "owned memory excludes the certificate object");
  require(memory.usable >= memory.requested,
          "allocator usable bytes are below requested bytes");
  if (bitmap) {
    require(memory.requested >= (domain + 7) / 8,
            "bitmap memory is below its occupancy payload");
  }
}

inline void check_current(const positive::Certificate& certificate,
                          const std::vector<uint8_t>& oracle,
                          uint64_t sequence, const std::string& context) {
  require(certificate.live_count() == population(oracle),
          context + ": live count differs from oracle");
  for (uint64_t id = 0; id < oracle.size(); ++id) {
    const bool expected = oracle[id] != 0;
    if (certificate.current(id) != expected ||
        certificate.contains(id, sequence) != expected) {
      throw std::runtime_error("positive membership: " + context +
                               ": current mismatch at ID " +
                               std::to_string(id));
    }
  }
}

// Returning UNKNOWN/false for a historical present key is allowed; returning
// PRESENT/true for a historical absent key is never allowed.
inline void check_history(const positive::Certificate& certificate,
                          const std::vector<std::vector<uint8_t>>& history,
                          uint64_t first_sequence) {
  for (size_t version = 0; version < history.size(); ++version) {
    const uint64_t snapshot = first_sequence + version;
    for (uint64_t id = 0; id < history[version].size(); ++id) {
      if (certificate.contains(id, snapshot)) {
        require(snapshot >= certificate.source_seq(),
                "a snapshot below the source floor was accepted");
        if (!history[version][id]) {
          throw std::runtime_error(
              "positive membership: false historical positive at ID " +
              std::to_string(id) + ", snapshot " +
              std::to_string(snapshot));
        }
      }
    }
  }
  if (first_sequence != 0) {
    for (uint64_t id = 0; id < history.front().size(); ++id) {
      require(!certificate.contains(id, first_sequence - 1),
              "snapshot predating the original certificate was accepted");
    }
  }
}

inline void boundary_fixture(uint64_t domain, unsigned pattern, bool bitmap) {
  std::vector<uint8_t> state(domain);
  for (uint64_t id = 0; id < domain; ++id) {
    // Includes all-present/all-hole blocks, sparse holes, and sparse positives.
    state[id] = pattern == 0 ? 0 : pattern == 1 ? 1 :
                pattern == 2 ? id % 97 != 0 : id % 97 == 0;
  }
  constexpr uint64_t initial_sequence = 100;
  uint64_t sequence = initial_sequence;
  positive::Certificate certificate(domain, state, sequence, 8, bitmap);
  require(certificate.source_seq() == initial_sequence,
          "constructor source sequence differs");
  require(!certificate.frozen(), "new certificate has a frozen overlay");
  require(certificate.overlay_size() == 0, "new overlay is nonempty");
  check_memory(certificate, domain, bitmap);
  check_current(certificate, state, sequence, "initial boundary fixture");
  for (uint64_t id = 0; id < domain; ++id) {
    require(!certificate.contains(id, sequence - 1),
            "initial snapshot floor was ignored");
  }

  std::vector<uint64_t> ids{0, domain - 1, domain / 2};
  if (domain > 65535) ids.push_back(65535);
  if (domain > 65536) ids.push_back(65536);
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  for (uint64_t id : ids) {
    state[id] ^= 1;
    certificate.set(id, state[id] != 0, ++sequence);
    const size_t entries = certificate.overlay_size();
    certificate.set(id, state[id] != 0, ++sequence);
    require(certificate.overlay_size() == entries,
            "repeated same-ID write grew the overlay");
  }
  check_current(certificate, state, sequence, "boundary mutations");
  const uint64_t cut = sequence;
  certificate.freeze();
  require(certificate.frozen(), "freeze did not retain its overlay");
  check_current(certificate, state, sequence, "frozen boundary mutations");
  for (uint64_t id : ids) {
    state[id] ^= 1;
    certificate.set(id, state[id] != 0, ++sequence);
  }
  check_current(certificate, state, sequence, "active overrides frozen");
  certificate.merge(cut);
  require(!certificate.frozen(), "merge retained the folded overlay");
  require(certificate.source_seq() == cut, "merge source floor differs");
  check_current(certificate, state, sequence, "publication preserves active");
  check_memory(certificate, domain, bitmap);
  certificate.freeze();
  certificate.merge(sequence);
  require(certificate.overlay_size() == 0,
          "fully folded overlay retains logical entries");
  check_current(certificate, state, sequence, "all boundary updates folded");
  check_memory(certificate, domain, bitmap);
}

inline void historical_fixture(bool bitmap) {
  constexpr uint64_t first_sequence = 100;
  uint64_t sequence = first_sequence;
  std::vector<uint8_t> state{1, 0, 1, 0, 1, 0, 1, 0};
  std::vector<std::vector<uint8_t>> history{state};
  positive::Certificate certificate(state.size(), state, sequence, 8, bitmap);
  auto mutate = [&](uint64_t id, bool present) {
    certificate.set(id, present, ++sequence);
    state[id] = present;
    history.push_back(state);
    check_current(certificate, state, sequence, "historical mutation");
    check_history(certificate, history, first_sequence);
  };

  mutate(0, false);  // F-delete followed by A-add below.
  mutate(1, true);   // F-add followed by A-delete below.
  mutate(2, false);
  mutate(2, true);   // Delete/reinsert before the cut.
  const uint64_t cut = sequence;
  certificate.freeze();
  check_history(certificate, history, first_sequence);
  mutate(0, true);
  mutate(1, false);
  mutate(3, true);   // Addition to a base hole after the cut.
  mutate(4, false);
  mutate(4, true);   // Delete/reinsert in the active overlay.
  mutate(5, false);  // Repeated deletion of an already absent key.
  mutate(5, false);
  mutate(6, true);   // Repeated insertion of an already present key.
  mutate(6, true);
  certificate.merge(cut);
  check_current(certificate, state, sequence, "historical merge");
  check_history(certificate, history, first_sequence);
  certificate.freeze();
  certificate.merge(sequence);
  check_current(certificate, state, sequence, "historical final fold");
  check_history(certificate, history, first_sequence);
}

inline void random_fixture(bool bitmap) {
  constexpr uint64_t domain = 257;
  constexpr uint64_t first_sequence = 100;
  uint64_t sequence = first_sequence;
  uint64_t random = 0x98dcb46a27135e0fULL;
  std::vector<uint8_t> state(domain);
  for (auto& present : state) present = next_random(random) % 100 < 85;
  std::vector<std::vector<uint8_t>> history{state};
  positive::Certificate certificate(domain, state, sequence, domain, bitmap);
  auto mutate = [&] {
    const uint64_t id = next_random(random) % domain;
    // Both state-changing mutations and repeated noops are intentional.
    const bool present = (next_random(random) & 1) != 0;
    certificate.set(id, present, ++sequence);
    state[id] = present;
    history.push_back(state);
    check_current(certificate, state, sequence, "random mutation");
  };
  for (unsigned round = 0; round < 12; ++round) {
    for (unsigned op = 0; op < 31; ++op) mutate();
    const uint64_t cut = sequence;
    certificate.freeze();
    for (unsigned op = 0; op < 7; ++op) mutate();
    check_history(certificate, history, first_sequence);
    certificate.merge(cut);
    check_current(certificate, state, sequence, "random merge");
    check_history(certificate, history, first_sequence);
    check_memory(certificate, domain, bitmap);
  }
  certificate.freeze();
  certificate.merge(sequence);
  require(certificate.overlay_size() == 0, "random final overlay is nonempty");
  check_current(certificate, state, sequence, "random final fold");
  check_history(certificate, history, first_sequence);
}

inline void rejection_and_empty_merge_fixture(bool bitmap) {
  require_throws<std::invalid_argument>([&] {
    positive::Certificate invalid(0, {}, 100, 2, bitmap);
  }, "empty domain was accepted");
  require_throws<std::invalid_argument>([&] {
    positive::Certificate invalid(1, {1, 0}, 100, 2, bitmap);
  }, "domain/occupancy mismatch was accepted");
  require_throws<std::invalid_argument>([&] {
    positive::Certificate invalid(1, {1}, 100, 0, bitmap);
  }, "zero overlay capacity was accepted");

  std::vector<uint8_t> state{1, 0, 1, 0};
  positive::Certificate certificate(state.size(), state, 100, 2, bitmap);
  require(!certificate.current(state.size()) &&
              !certificate.contains(state.size(), 100),
          "coordinate outside the domain was accepted");
  require_throws<std::out_of_range>([&] {
    certificate.set(state.size(), true, 101);
  }, "out-of-domain write was accepted");
  certificate.set(0, false, 101);
  state[0] = 0;
  certificate.set(1, true, 102);
  state[1] = 1;
  require_throws<std::length_error>([&] {
    certificate.set(2, false, 103);
  }, "full overlay accepted a new coordinate");
  check_current(certificate, state, 102, "rejected full-overlay write");
  // A rejected write must not advance the sequence or alter the live count.
  // An existing coordinate remains writable at capacity, including a noop.
  certificate.set(0, true, 102);
  state[0] = 1;
  certificate.set(0, true, 102);
  require_throws<std::invalid_argument>([&] {
    certificate.set(3, true, 101);
  }, "nonmonotone write sequence was accepted");
  check_current(certificate, state, 102, "rejected nonmonotone write");

  certificate.freeze();
  require_throws<std::logic_error>([&] { certificate.freeze(); },
                                   "second frozen overlay was permitted");
  require_throws<std::invalid_argument>([&] { certificate.merge(101); },
                                        "merge below the frozen cut was accepted");
  require(certificate.frozen(), "invalid merge dropped the frozen overlay");
  check_current(certificate, state, 102, "rejected merge");
  certificate.set(2, false, 103);
  state[2] = 0;
  certificate.set(3, true, 104);
  state[3] = 1;
  const auto before_merge = certificate.memory();
  certificate.merge(102);
  check_current(certificate, state, 104, "capacity fixture publication");
  require(certificate.last_merge_peak_requested() >= before_merge.requested,
          "merge peak excludes simultaneous active and frozen overlays");
  require(certificate.last_merge_peak_usable() >= before_merge.usable,
          "merge allocator peak excludes existing allocations");
  certificate.freeze();
  certificate.merge(104);
  require(certificate.overlay_size() == 0,
          "capacity fixture failed to fold all entries");
  const auto reserved_empty = certificate.memory();
  certificate.freeze();
  const auto frozen_empty = certificate.memory();
  require(frozen_empty.requested > reserved_empty.requested,
          "empty reserved frozen overlay is absent from accounting");
  certificate.merge(104);
  require(certificate.last_merge_rebuilt_blocks() == 0 &&
              certificate.last_merge_scanned_slots() == 0,
          "empty merge rebuilt untouched blocks");
  check_current(certificate, state, 104, "empty merge");
  check_memory(certificate, state.size(), bitmap);
}

}  // namespace positive_membership_test_detail

inline void run_positive_membership_tests() {
  using namespace positive_membership_test_detail;
  for (bool bitmap : {false, true}) {
    for (uint64_t domain : {uint64_t{1}, uint64_t{65535}, uint64_t{65536},
                            uint64_t{65537}}) {
      for (unsigned pattern = 0; pattern < 4; ++pattern) {
        boundary_fixture(domain, pattern, bitmap);
      }
    }
    historical_fixture(bitmap);
    random_fixture(bitmap);
    rejection_and_empty_merge_fixture(bitmap);
  }
}
