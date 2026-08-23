#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/status.h>
#include <rocksdb/utilities/checkpoint.h>

#include <iostream>
#include <memory>
#include <string>

int main(int argc, char **argv) {
  if (argc != 3) {
    std::cerr << "usage: " << argv[0]
              << " SOURCE_DATABASE CHECKPOINT_DIRECTORY\n";
    return 2;
  }

  const std::string source = argv[1];
  const std::string destination = argv[2];

  rocksdb::Options options;
  options.create_if_missing = false;
  options.num_levels = 8;
  rocksdb::DB *raw_db = nullptr;
  rocksdb::Status status = rocksdb::DB::Open(options, source, &raw_db);
  if (!status.ok()) {
    std::cerr << "DB::Open(" << source << "): " << status.ToString() << "\n";
    return 1;
  }
  std::unique_ptr<rocksdb::DB> db(raw_db);

  rocksdb::Checkpoint *raw_checkpoint = nullptr;
  status = rocksdb::Checkpoint::Create(db.get(), &raw_checkpoint);
  if (!status.ok()) {
    std::cerr << "Checkpoint::Create: " << status.ToString() << "\n";
    return 1;
  }
  std::unique_ptr<rocksdb::Checkpoint> checkpoint(raw_checkpoint);

  status = checkpoint->CreateCheckpoint(destination);
  if (!status.ok()) {
    std::cerr << "CreateCheckpoint(" << destination
              << "): " << status.ToString() << "\n";
    return 1;
  }

  std::cout << "ROCKS_CHECKPOINT source=" << source
            << " destination=" << destination << " status=OK\n";
  return 0;
}
