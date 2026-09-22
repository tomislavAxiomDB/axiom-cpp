#ifndef YCSB_BFTREE_DB_H_
#define YCSB_BFTREE_DB_H_
#include "core/db.h"
#include <array>
#include <memory>

namespace ycsbc {
class BfTreeDB final : public DB {
 public:
  BfTreeDB();
  ~BfTreeDB() override;
  void ValidateConfiguration();
  void Init() override;
  void Cleanup() override;
  Status Read(const std::string&, const std::string&, const std::vector<std::string>*,
              std::vector<Field>&) override;
  Status Scan(const std::string&, const std::string&, int, const std::vector<std::string>*,
              std::vector<std::vector<Field>>&) override;
  Status Update(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Insert(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Delete(const std::string&, const std::string&) override;
 private:
  struct Config;
  struct State;
  std::shared_ptr<State> state_;
  std::array<uint64_t, 5> counts_{}; // reads, missing, puts, scans, deletes; client-owned.
  std::array<uint8_t, 4096> read_buffer_{};
  std::string encode_buffer_;
  Config ReadConfiguration() const;
  void Decode(const char*, size_t, const std::vector<std::string>*, std::vector<Field>&) const;
};
}
#endif
