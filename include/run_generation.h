#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace axiom {

// Configuration-sized durable authority, never a per-key routing table. A
// generation's complete output marker commits this record. Before that marker
// exists all inputs remain the recovery authority; no input file may retire.
struct RunGenerationInput {
    uint16_t physical = 0;
    uint64_t min_seq = 0;
    uint64_t max_seq = 0;
};

struct RunGeneration {
    uint16_t physical = 0;
    uint16_t route_value = 0;
    uint64_t min_seq = 0;
    uint64_t max_seq = 0;
    std::vector<RunGenerationInput> inputs;
};

std::error_code SaveRunGeneration(const std::string& directory,
                                 const RunGeneration& generation);
std::error_code LoadRunGeneration(const std::string& directory, uint16_t physical,
                                 std::optional<RunGeneration>& generation);

// Startup only, before route replay and allocator publication. Finish EXACT
// committed input retirements, matching both physical ID and sequence envelope
// so an ID reused by an independent newer run can never be deleted. Calls are
// idempotent across crashes during recovery itself. Unknown/corrupt authority
// fails closed. Never infer supersession from age, file order, or range overlap.
std::error_code RecoverRunGenerations(const std::string& directory);

}  // namespace axiom
