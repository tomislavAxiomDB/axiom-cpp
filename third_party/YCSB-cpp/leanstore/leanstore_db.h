#ifndef YCSB_LEANSTORE_DB_H_
#define YCSB_LEANSTORE_DB_H_

#include <memory>
#include <string>
#include <vector>

#include "core/db.h"

namespace ycsbc {

// Binding for upstream LeanStore no-exmap, pinned in the campaign provenance.
// One native worker slot belongs to each YCSB client; no per-operation RPC.
// The supported workload uses full, fixed-size rows and binary keys. Native
// transaction isolation/redo limitations must be reported with the results.
class LeanStoreDB final : public DB {
 public:
  LeanStoreDB();
  ~LeanStoreDB() override;
  void Init() override;
  void Cleanup() override;
  // Also overrides the hook in the frozen benchmark DB interface. Omitting the
  // keyword keeps the binding source usable with older repository interfaces.
  void ValidateConfiguration();

  Status Read(const std::string&, const std::string&, const std::vector<std::string>*,
              std::vector<Field>&) override;
  Status Scan(const std::string&, const std::string&, int, const std::vector<std::string>*,
              std::vector<std::vector<Field>>&) override;
  Status Update(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Insert(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Delete(const std::string&, const std::string&) override;

 private:
  struct State;
  struct Config;
  struct Operation;
  std::shared_ptr<State> state_;
  unsigned worker_id_ = 0;
  unsigned field_count_ = 0;
  size_t value_length_ = 0;
  Operation Enter();
  Config ReadConfiguration() const;
  std::string Encode(const std::vector<Field>&) const;
  void Decode(const char*, size_t, const std::vector<std::string>*, std::vector<Field>&) const;
};

}  // namespace ycsbc
#endif
