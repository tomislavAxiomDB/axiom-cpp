#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace axiom {
class Database;
}

namespace ycsbc {

class AxiomMemoryLedger {
 public:
  AxiomMemoryLedger();
  ~AxiomMemoryLedger();
  AxiomMemoryLedger(const AxiomMemoryLedger&) = delete;
  AxiomMemoryLedger& operator=(const AxiomMemoryLedger&) = delete;

  void Start(const std::string& path, uint64_t interval_ms);
  void MaybeCapture(axiom::Database* db);
  void Capture(axiom::Database* db, const char* label);
  void PrintAndClose();
  bool enabled() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ycsbc
