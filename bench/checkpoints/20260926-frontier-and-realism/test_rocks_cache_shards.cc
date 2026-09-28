// Configuration-only qualification. Build/run between measured trials only.
#include "rocksdb/rocksdb_db.h"
#include <rocksdb/cache.h>
#include <rocksdb/advanced_cache.h>
#include <rocksdb/table.h>
#include <iostream>
#include <stdexcept>

namespace ycsbc {
struct RocksdbMicrocacheTestAccess {
  static rocksdb::Options Options(const utils::Properties& props) {
    RocksdbDB adapter;
    rocksdb::Options options;
    std::vector<rocksdb::ColumnFamilyDescriptor> families;
    adapter.GetOptions(props, &options, &families);
    return options;
  }
  static int References() { return RocksdbDB::ref_cnt_; }
};
}

namespace {
void Check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

void Configuration() {
  using Access = ycsbc::RocksdbMicrocacheTestAccess;
  for (const size_t bytes : {size_t{65536}, size_t{2} << 30, size_t{6} << 30}) {
    ycsbc::utils::Properties props;
    props.SetProperty("rocksdb.preset", "meta_direct_microcache");
    props.SetProperty("rocksdb.cache_size", std::to_string(bytes));
    const int bits = bytes == 65536 ? 0 : 6;
    // Omission exercises the historical microcache default.
    if (bits) props.SetProperty("rocksdb.cache_shard_bits", std::to_string(bits));
    const auto options = Access::Options(props);
    const auto* table = options.table_factory->GetOptions<rocksdb::BlockBasedTableOptions>();
    Check(table && table->block_cache, "missing data cache");
    const auto& cache = table->block_cache;
    Check(cache->GetCapacity() == bytes, "capacity changed");
    Check(cache->GetPrintableOptions().find("num_shard_bits : " + std::to_string(bits) + "\n") !=
              std::string::npos, "native shard count differs from request");
    Check(!cache->HasStrictCapacityLimit(), "pin overage policy changed");
    Check(!table->cache_index_and_filter_blocks, "metadata residency changed");
    Check(options.use_direct_reads && options.use_direct_io_for_flush_and_compaction,
          "direct I/O disabled");
    const auto& charges = table->cache_usage_options.options_overrides;
    Check(charges.at(rocksdb::CacheEntryRole::kBlockBasedTableReader).charged ==
                  rocksdb::CacheEntryRoleOptions::Decision::kDisabled &&
              charges.at(rocksdb::CacheEntryRole::kFileMetadata).charged ==
                  rocksdb::CacheEntryRoleOptions::Decision::kDisabled,
          "independent metadata charged to data cache");
  }
}

void InvalidBeforeAcquiringReference() {
  for (const char* value : {"", "-1", "+6", " 6", "6x", "20", "999999999999999999999"}) {
    ycsbc::utils::Properties props;
    props.SetProperty("rocksdb.preset", "meta_direct_microcache");
    props.SetProperty("rocksdb.cache_shard_bits", value);
    ycsbc::RocksdbDB adapter;
    adapter.SetProps(&props);
    bool rejected = false;
    try {
      adapter.Init();
    } catch (const std::exception& error) {
      rejected = std::string(error.what()).find("cache_shard_bits") != std::string::npos;
    }
    Check(rejected && ycsbc::RocksdbMicrocacheTestAccess::References() == 0,
          "invalid sharding reached shared-handle/file mutation");
  }
}
}

int main() {
  try {
    Configuration();
    InvalidBeforeAcquiringReference();
    std::cout << "Rocks cache-shard configuration PASS\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Rocks cache-shard configuration FAIL: " << error.what() << '\n';
    return 1;
  }
}
