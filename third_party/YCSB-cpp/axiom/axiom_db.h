#pragma once

#include "core/db.h"
#include "database.h"

#include <memory>
#include <mutex>
#include <atomic>

namespace ycsbc {

class AxiomDB final : public DB {
 public:
  void Init() override;
  void Cleanup() override;
  Status Read(const std::string&, const std::string&, const std::vector<std::string>*,
              std::vector<Field>&) override;
  Status Scan(const std::string&, const std::string&, int,
              const std::vector<std::string>*, std::vector<std::vector<Field>>&) override;
  Status Update(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Insert(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Delete(const std::string&, const std::string&) override;

 private:
  static std::mutex mu_;
  // The pool mount outlives the database when selecting a child namespace.
  static std::unique_ptr<axiom::storage::Mount> pool_mount_;
  static std::unique_ptr<axiom::Database> db_;
  static unsigned refs_;
  static bool debug_misses_;
  static std::mutex debug_log_mu_;
  static std::atomic<uint32_t> debug_miss_count_;
  static std::atomic<uint64_t> read_not_found_count_;
  static std::atomic<uint64_t> read_get_error_count_;
  static std::atomic<uint64_t> read_decode_error_count_;
  // Workload E accounting: transactions and returned items are different
  // quantities and both are reported.
  static std::atomic<uint64_t> scan_count_;
  static std::atomic<uint64_t> scan_items_;
  static std::atomic<uint64_t> scan_error_count_;
  static std::atomic<uint64_t> scan_decode_error_count_;
};

DB* NewAxiomDB();
}
