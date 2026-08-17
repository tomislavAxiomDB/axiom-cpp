#pragma once
#include "core/db.h"
#include <splinterdb/splinterdb.h>
#include <mutex>
namespace ycsbc {
class SplinterDB final : public DB {
 public:
  void Init() override; void Cleanup() override;
  Status Read(const std::string&, const std::string&, const std::vector<std::string>*, std::vector<Field>&) override;
  Status Scan(const std::string&, const std::string&, int, const std::vector<std::string>*, std::vector<std::vector<Field>>&) override;
  Status Update(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Insert(const std::string&, const std::string&, std::vector<Field>&) override;
  Status Delete(const std::string&, const std::string&) override;
 private:
  static std::mutex mu_; static splinterdb* db_; static unsigned refs_;
};
DB* NewSplinterDB();
}
