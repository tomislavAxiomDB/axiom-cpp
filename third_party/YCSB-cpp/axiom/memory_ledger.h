#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace axiom {
class Database;
struct ProcessMemorySnapshot;
}

namespace ycsbc {

class AxiomMemoryLedger {
 public:
  AxiomMemoryLedger();
  ~AxiomMemoryLedger();
  AxiomMemoryLedger(const AxiomMemoryLedger&) = delete;
  AxiomMemoryLedger& operator=(const AxiomMemoryLedger&) = delete;

  void Start(const std::string& path, uint64_t interval_ms,
             uint64_t record_count, bool resident_only = true);
  void MaybeCapture(
      axiom::Database* db,
      const axiom::ProcessMemorySnapshot* process_memory = nullptr);
  void Capture(axiom::Database* db, const char* label,
               const axiom::ProcessMemorySnapshot* process_memory = nullptr);
  void PrintAndClose();
  bool enabled() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ycsbc
