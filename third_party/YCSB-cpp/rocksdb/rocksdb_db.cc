//
//  rocksdb_db.cc
//  YCSB-cpp
//
//  Copyright (c) 2020 Youngjae Lee <ls4154.lee@gmail.com>.
//  Modifications Copyright 2023 Chengye YU <yuchengye2013 AT outlook.com>.
//

#include "rocksdb_db.h"

#include "core/core_workload.h"
#include "core/db_factory.h"
#include "utils/utils.h"

#include <rocksdb/cache.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/merge_operator.h>
#include <rocksdb/status.h>
#include <rocksdb/utilities/options_util.h>
#include <rocksdb/write_batch.h>
#include <chrono>
#include <iostream>

namespace {
  const std::string PROP_NAME = "rocksdb.dbname";
  const std::string PROP_NAME_DEFAULT = "";

  const std::string PROP_FORMAT = "rocksdb.format";
  const std::string PROP_FORMAT_DEFAULT = "single";

  const std::string PROP_MERGEUPDATE = "rocksdb.mergeupdate";
  const std::string PROP_MERGEUPDATE_DEFAULT = "false";

  const std::string PROP_DESTROY = "rocksdb.destroy";
  const std::string PROP_DESTROY_DEFAULT = "false";

  const std::string PROP_COMPRESSION = "rocksdb.compression";
  const std::string PROP_COMPRESSION_DEFAULT = "no";

  const std::string PROP_MAX_BG_JOBS = "rocksdb.max_background_jobs";
  const std::string PROP_MAX_BG_JOBS_DEFAULT = "0";

  const std::string PROP_MAX_SUBCOMPACTIONS = "rocksdb.max_subcompactions";
  const std::string PROP_MAX_SUBCOMPACTIONS_DEFAULT = "0";

  const std::string PROP_TARGET_FILE_SIZE_BASE = "rocksdb.target_file_size_base";
  const std::string PROP_TARGET_FILE_SIZE_BASE_DEFAULT = "0";

  const std::string PROP_TARGET_FILE_SIZE_MULT = "rocksdb.target_file_size_multiplier";
  const std::string PROP_TARGET_FILE_SIZE_MULT_DEFAULT = "0";

  const std::string PROP_MAX_BYTES_FOR_LEVEL_BASE = "rocksdb.max_bytes_for_level_base";
  const std::string PROP_MAX_BYTES_FOR_LEVEL_BASE_DEFAULT = "0";

  const std::string PROP_WRITE_BUFFER_SIZE = "rocksdb.write_buffer_size";
  const std::string PROP_WRITE_BUFFER_SIZE_DEFAULT = "0";

  const std::string PROP_MAX_WRITE_BUFFER = "rocksdb.max_write_buffer_number";
  const std::string PROP_MAX_WRITE_BUFFER_DEFAULT = "0";

  const std::string PROP_COMPACTION_PRI = "rocksdb.compaction_pri";
  const std::string PROP_COMPACTION_PRI_DEFAULT = "-1";

  const std::string PROP_MAX_OPEN_FILES = "rocksdb.max_open_files";
  const std::string PROP_MAX_OPEN_FILES_DEFAULT = "-1";

  const std::string PROP_L0_COMPACTION_TRIGGER = "rocksdb.level0_file_num_compaction_trigger";
  const std::string PROP_L0_COMPACTION_TRIGGER_DEFAULT = "0";

  const std::string PROP_L0_SLOWDOWN_TRIGGER = "rocksdb.level0_slowdown_writes_trigger";
  const std::string PROP_L0_SLOWDOWN_TRIGGER_DEFAULT = "0";

  const std::string PROP_L0_STOP_TRIGGER = "rocksdb.level0_stop_writes_trigger";
  const std::string PROP_L0_STOP_TRIGGER_DEFAULT = "0";

  const std::string PROP_USE_DIRECT_WRITE = "rocksdb.use_direct_io_for_flush_compaction";
  const std::string PROP_USE_DIRECT_WRITE_DEFAULT = "false";

  const std::string PROP_USE_DIRECT_READ = "rocksdb.use_direct_reads";
  const std::string PROP_USE_DIRECT_READ_DEFAULT = "false";

  const std::string PROP_USE_MMAP_WRITE = "rocksdb.allow_mmap_writes";
  const std::string PROP_USE_MMAP_WRITE_DEFAULT = "false";

  const std::string PROP_USE_MMAP_READ = "rocksdb.allow_mmap_reads";
  const std::string PROP_USE_MMAP_READ_DEFAULT = "false";

  const std::string PROP_CACHE_SIZE = "rocksdb.cache_size";
  const std::string PROP_CACHE_SIZE_DEFAULT = "0";

  const std::string PROP_COMPRESSED_CACHE_SIZE = "rocksdb.compressed_cache_size";
  const std::string PROP_COMPRESSED_CACHE_SIZE_DEFAULT = "0";

  const std::string PROP_BLOOM_BITS = "rocksdb.bloom_bits";
  const std::string PROP_BLOOM_BITS_DEFAULT = "0";

  const std::string PROP_INCREASE_PARALLELISM = "rocksdb.increase_parallelism";
  const std::string PROP_INCREASE_PARALLELISM_DEFAULT = "false";

  const std::string PROP_OPTIMIZE_LEVELCOMP = "rocksdb.optimize_level_style_compaction";
  const std::string PROP_OPTIMIZE_LEVELCOMP_DEFAULT = "false";

  const std::string PROP_OPTIONS_FILE = "rocksdb.optionsfile";
  const std::string PROP_OPTIONS_FILE_DEFAULT = "";

  const std::string PROP_ENV_URI = "rocksdb.env_uri";
  const std::string PROP_ENV_URI_DEFAULT = "";

  const std::string PROP_FS_URI = "rocksdb.fs_uri";
  const std::string PROP_FS_URI_DEFAULT = "";

  const std::string PROP_SYNC = "rocksdb.sync";
  const std::string PROP_SYNC_DEFAULT = "false";

  const std::string PROP_WAIT_FOR_COMPACT = "rocksdb.wait_for_compact_on_cleanup";
  const std::string PROP_WAIT_FOR_COMPACT_DEFAULT = "false";

  const std::string PROP_BLOCK_SIZE = "rocksdb.block_size";
  const std::string PROP_BLOCK_ALIGN = "rocksdb.block_align";
  const std::string PROP_MIN_WRITE_BUFFER = "rocksdb.min_write_buffer_number_to_merge";
  const std::string PROP_DYNAMIC_LEVEL_BYTES = "rocksdb.level_compaction_dynamic_level_bytes";
  const std::string PROP_PIPELINED_WRITE = "rocksdb.enable_pipelined_write";
  const std::string PROP_WRITE_THREAD_MAX_YIELD_USEC =
      "rocksdb.write_thread_max_yield_usec";
  const std::string PROP_WRITE_THREAD_SLOW_YIELD_USEC =
      "rocksdb.write_thread_slow_yield_usec";
  const std::string PROP_WAL_BYTES_PER_SYNC = "rocksdb.wal_bytes_per_sync";
  const std::string PROP_PRESET = "rocksdb.preset";

  static std::shared_ptr<rocksdb::Env> env_guard;
  static std::shared_ptr<rocksdb::Cache> block_cache;
#if ROCKSDB_MAJOR < 8
  static std::shared_ptr<rocksdb::Cache> block_cache_compressed;
#endif
} // anonymous

namespace ycsbc {

std::vector<rocksdb::ColumnFamilyHandle *> RocksdbDB::cf_handles_;
rocksdb::DB *RocksdbDB::db_ = nullptr;
int RocksdbDB::ref_cnt_ = 0;
std::mutex RocksdbDB::mu_;
rocksdb::WriteOptions RocksdbDB::wopt_;
bool RocksdbDB::wait_for_compact_on_cleanup_ = false;

namespace {

// The metadata-only comparison contract is intentional:
//
// * BlockBasedTableOptions::cache_index_and_filter_blocks=false makes each
//   table reader preload and retain its index/filter blocks outside the block
//   cache (see the RocksDB table.h contract).
// * no_block_cache=true means there is nowhere for data blocks to be cached.
// * fill_cache=false states the foreground side of the same contract
//   explicitly. It is redundant while no_block_cache=true, but prevents a
//   future cache configuration change from silently turning this benchmark
//   into a hot-data-cache comparison.
rocksdb::ReadOptions MetadataResidentDataUncachedReadOptions() {
  rocksdb::ReadOptions options;
  options.fill_cache = false;
  return options;
}

void PrintMemoryProperties(rocksdb::DB *db, const char *phase) {
  struct Property {
    const char *label;
    const std::string *name;
  };
  const Property properties[] = {
      {"table_readers_bytes",
       &rocksdb::DB::Properties::kEstimateTableReadersMem},
      {"block_cache_bytes", &rocksdb::DB::Properties::kBlockCacheUsage},
      {"block_cache_pinned_bytes",
       &rocksdb::DB::Properties::kBlockCachePinnedUsage},
      {"memtables_bytes", &rocksdb::DB::Properties::kSizeAllMemTables},
  };

  std::cout << "ROCKS_MEMORY phase=" << phase;
  for (const Property &property : properties) {
    uint64_t value = 0;
    const bool supported =
        db->GetAggregatedIntProperty(*property.name, &value);
    std::cout << " " << property.label << "=";
    if (supported) {
      std::cout << value;
    } else {
      std::cout << "unsupported";
    }
  }
  std::cout << std::endl;
}

void PrintStructuralProperties(rocksdb::DB *db, const char *phase) {
  struct IntProperty {
    const char *label;
    const std::string *name;
  };
  const IntProperty int_properties[] = {
      {"estimated_keys", &rocksdb::DB::Properties::kEstimateNumKeys},
      {"base_level", &rocksdb::DB::Properties::kBaseLevel},
      {"total_sst_bytes", &rocksdb::DB::Properties::kTotalSstFilesSize},
      {"live_sst_bytes", &rocksdb::DB::Properties::kLiveSstFilesSize},
      {"pending_compaction_bytes",
       &rocksdb::DB::Properties::kEstimatePendingCompactionBytes},
      {"immutable_memtables",
       &rocksdb::DB::Properties::kNumImmutableMemTable},
      {"running_flushes", &rocksdb::DB::Properties::kNumRunningFlushes},
      {"running_compactions",
       &rocksdb::DB::Properties::kNumRunningCompactions},
      {"actual_delayed_write_rate",
       &rocksdb::DB::Properties::kActualDelayedWriteRate},
      {"write_stopped", &rocksdb::DB::Properties::kIsWriteStopped},
      {"background_errors", &rocksdb::DB::Properties::kBackgroundErrors},
  };

  std::cout << "ROCKS_STATE phase=" << phase;
  for (const IntProperty &property : int_properties) {
    uint64_t value = 0;
    const bool supported =
        db->GetAggregatedIntProperty(*property.name, &value);
    std::cout << " " << property.label << "=";
    if (supported) {
      std::cout << value;
    } else {
      std::cout << "unsupported";
    }
  }
  std::cout << std::endl;

  struct StringProperty {
    const char *label;
    const std::string *name;
  };
  const StringProperty string_properties[] = {
      {"levelstats", &rocksdb::DB::Properties::kLevelStats},
      {"cfstats", &rocksdb::DB::Properties::kCFStatsNoFileHistogram},
      {"dbstats", &rocksdb::DB::Properties::kDBStats},
      {"cf_write_stalls", &rocksdb::DB::Properties::kCFWriteStallStats},
      {"db_write_stalls", &rocksdb::DB::Properties::kDBWriteStallStats},
  };
  for (const StringProperty &property : string_properties) {
    std::string value;
    const bool supported = db->GetProperty(*property.name, &value);
    std::cout << "ROCKS_PROPERTY_BEGIN phase=" << phase
              << " name=" << property.label << std::endl;
    if (supported) {
      std::cout << value;
      if (value.empty() || value.back() != '\n') std::cout << '\n';
    } else {
      std::cout << "unsupported\n";
    }
    std::cout << "ROCKS_PROPERTY_END phase=" << phase
              << " name=" << property.label << std::endl;
  }
}

}  // namespace

void RocksdbDB::Init() {
// merge operator disabled by default due to link error
#ifdef USE_MERGEUPDATE
  class YCSBUpdateMerge : public rocksdb::AssociativeMergeOperator {
   public:
    virtual bool Merge(const rocksdb::Slice &key, const rocksdb::Slice *existing_value,
                       const rocksdb::Slice &value, std::string *new_value,
                       rocksdb::Logger *logger) const override {
      assert(existing_value);

      std::vector<Field> values;
      const char *p = existing_value->data();
      const char *lim = p + existing_value->size();
      DeserializeRow(values, p, lim);

      std::vector<Field> new_values;
      p = value.data();
      lim = p + value.size();
      DeserializeRow(new_values, p, lim);

      for (Field &new_field : new_values) {
        bool found = false;
        for (Field &field : values) {
          if (field.name == new_field.name) {
            found = true;
            field.value = new_field.value;
            break;
          }
        }
        if (!found) {
          values.push_back(new_field);
        }
      }

      SerializeRow(values, *new_value);
      return true;
    }

    virtual const char *Name() const override {
      return "YCSBUpdateMerge";
    }
  };
#endif
  const std::lock_guard<std::mutex> lock(mu_);

  const utils::Properties &props = *props_;
  wait_for_compact_on_cleanup_ =
      props.GetProperty(PROP_WAIT_FOR_COMPACT, PROP_WAIT_FOR_COMPACT_DEFAULT) == "true";
  const std::string format = props.GetProperty(PROP_FORMAT, PROP_FORMAT_DEFAULT);
  if (format == "single") {
    format_ = kSingleRow;
    method_read_ = &RocksdbDB::ReadSingle;
    method_scan_ = &RocksdbDB::ScanSingle;
    method_update_ = &RocksdbDB::UpdateSingle;
    method_insert_ = &RocksdbDB::InsertSingle;
    method_delete_ = &RocksdbDB::DeleteSingle;
#ifdef USE_MERGEUPDATE
    if (props.GetProperty(PROP_MERGEUPDATE, PROP_MERGEUPDATE_DEFAULT) == "true") {
      method_update_ = &RocksdbDB::MergeSingle;
    }
#endif
  } else {
    throw utils::Exception("unknown format");
  }
  fieldcount_ = std::stoi(props.GetProperty(CoreWorkload::FIELD_COUNT_PROPERTY,
                                            CoreWorkload::FIELD_COUNT_DEFAULT));

  ref_cnt_++;
  if (db_) {
    return;
  }

  const std::string &db_path = props.GetProperty(PROP_NAME, PROP_NAME_DEFAULT);
  if (db_path == "") {
    throw utils::Exception("RocksDB db path is missing");
  }

  rocksdb::Options opt;
  opt.create_if_missing = true;
  std::vector<rocksdb::ColumnFamilyDescriptor> cf_descs;
  GetOptions(props, &opt, &cf_descs);
#ifdef USE_MERGEUPDATE
  opt.merge_operator.reset(new YCSBUpdateMerge);
#endif

  rocksdb::Status s;
  if (props.GetProperty(PROP_DESTROY, PROP_DESTROY_DEFAULT) == "true") {
    s = rocksdb::DestroyDB(db_path, opt);
    if (!s.ok()) {
      throw utils::Exception(std::string("RocksDB DestroyDB: ") + s.ToString());
    }
  }
  if (cf_descs.empty()) {
    s = rocksdb::DB::Open(opt, db_path, &db_);
  } else {
    s = rocksdb::DB::Open(opt, db_path, cf_descs, &cf_handles_, &db_);
  }
  if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Open: ") + s.ToString());
  }
  PrintMemoryProperties(db_, "open");
}

void RocksdbDB::Cleanup() { 
  const std::lock_guard<std::mutex> lock(mu_);
  if (--ref_cnt_) {
    return;
  }
  PrintMemoryProperties(db_, "cleanup_begin");
  // This is the foreground/load boundary: YCSB has stopped issuing writes,
  // while RocksDB is still open and any queued flush/compaction work remains
  // observable. Lifetime compaction bytes and stall counters explain whether
  // flat foreground throughput came from bounded write amplification, spare
  // device headroom, or RocksDB delaying work into cleanup.
  PrintStructuralProperties(db_, "cleanup_begin");
  if (wait_for_compact_on_cleanup_) {
    rocksdb::WaitForCompactOptions wait_options;
    wait_options.flush = true;
    wait_options.close_db = true;
    const auto begin = std::chrono::steady_clock::now();
    const rocksdb::Status status = db_->WaitForCompact(wait_options);
    const double seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - begin).count();
    std::cerr << "[rocksdb] WaitForCompact(flush=true,close_db=true) seconds="
              << seconds << " status=" << status.ToString() << std::endl;
    if (!status.ok()) {
      throw utils::Exception(std::string("RocksDB WaitForCompact: ") +
                             status.ToString());
    }
  }
  for (size_t i = 0; i < cf_handles_.size(); i++) {
    if (cf_handles_[i] != nullptr) {
      db_->DestroyColumnFamilyHandle(cf_handles_[i]);
      cf_handles_[i] = nullptr;
    }
  }
  delete db_;
  db_ = nullptr;
}

void RocksdbDB::GetOptions(const utils::Properties &props, rocksdb::Options *opt,
                           std::vector<rocksdb::ColumnFamilyDescriptor> *cf_descs) {
  std::string env_uri = props.GetProperty(PROP_ENV_URI, PROP_ENV_URI_DEFAULT);
  std::string fs_uri = props.GetProperty(PROP_FS_URI, PROP_FS_URI_DEFAULT);
  rocksdb::Env* env =  rocksdb::Env::Default();;
  if (!env_uri.empty() || !fs_uri.empty()) {
    rocksdb::Status s = rocksdb::Env::CreateFromUri(rocksdb::ConfigOptions(),
                                                    env_uri, fs_uri, &env, &env_guard);
    if (!s.ok()) {
      throw utils::Exception(std::string("RocksDB CreateFromUri: ") + s.ToString());
    }
    opt->env = env;
  }

  const std::string options_file = props.GetProperty(PROP_OPTIONS_FILE, PROP_OPTIONS_FILE_DEFAULT);
  if (options_file != "") {
    rocksdb::ConfigOptions config_options;
    config_options.ignore_unknown_options = false;
    config_options.input_strings_escaped = true;
    config_options.env = env;
    rocksdb::Status s = rocksdb::LoadOptionsFromFile(config_options, options_file, opt, cf_descs);
    if (!s.ok()) {
      throw utils::Exception(std::string("RocksDB LoadOptionsFromFile: ") + s.ToString());
    }
  } else {
    if (props.GetProperty(PROP_PRESET, "") == "meta_direct_nocache") {
      opt->compaction_style = rocksdb::kCompactionStyleLevel;
      opt->level0_file_num_compaction_trigger = 4;
      opt->level0_slowdown_writes_trigger = 20;
      opt->level0_stop_writes_trigger = 30;
      opt->num_levels = 8;
      opt->max_bytes_for_level_multiplier = 8;
      opt->write_buffer_size = 128ull << 20;
      opt->max_write_buffer_number = 8;
      opt->min_write_buffer_number_to_merge = 1;
      opt->max_background_jobs = 16;
      opt->max_subcompactions = 1;
      opt->bytes_per_sync = 1ull << 20;
      opt->wal_bytes_per_sync = 1ull << 20;
      opt->target_file_size_base = 128ull << 20;
      opt->max_bytes_for_level_base = 1024ull << 20;
      opt->level_compaction_dynamic_level_bytes = true;
      opt->enable_pipelined_write = true;
      opt->allow_concurrent_memtable_write = true;
      opt->compression = rocksdb::kNoCompression;
      opt->bottommost_compression = rocksdb::kNoCompression;
      opt->use_direct_reads = true;
      opt->use_direct_io_for_flush_and_compaction = true;

      uint64_t size_override = std::stoull(
          props.GetProperty(PROP_WRITE_BUFFER_SIZE,
                            PROP_WRITE_BUFFER_SIZE_DEFAULT));
      if (size_override != 0) {
        opt->write_buffer_size = size_override;
      }
      int int_override = std::stoi(
          props.GetProperty(PROP_MAX_WRITE_BUFFER,
                            PROP_MAX_WRITE_BUFFER_DEFAULT));
      if (int_override != 0) {
        opt->max_write_buffer_number = int_override;
      }
      int_override = std::stoi(props.GetProperty(PROP_MIN_WRITE_BUFFER, "0"));
      if (int_override != 0) {
        opt->min_write_buffer_number_to_merge = int_override;
      }
      int_override = std::stoi(
          props.GetProperty(PROP_MAX_BG_JOBS, PROP_MAX_BG_JOBS_DEFAULT));
      if (int_override != 0) {
        opt->max_background_jobs = int_override;
      }
      int_override = std::stoi(props.GetProperty(
          PROP_MAX_SUBCOMPACTIONS, PROP_MAX_SUBCOMPACTIONS_DEFAULT));
      if (int_override != 0) {
        opt->max_subcompactions = int_override;
      }
      size_override = std::stoull(props.GetProperty(
          PROP_TARGET_FILE_SIZE_BASE, PROP_TARGET_FILE_SIZE_BASE_DEFAULT));
      if (size_override != 0) {
        opt->target_file_size_base = size_override;
      }
      size_override = std::stoull(props.GetProperty(
          PROP_MAX_BYTES_FOR_LEVEL_BASE,
          PROP_MAX_BYTES_FOR_LEVEL_BASE_DEFAULT));
      if (size_override != 0) {
        opt->max_bytes_for_level_base = size_override;
      }
      int_override = std::stoi(props.GetProperty(
          PROP_L0_COMPACTION_TRIGGER, PROP_L0_COMPACTION_TRIGGER_DEFAULT));
      if (int_override != 0) {
        opt->level0_file_num_compaction_trigger = int_override;
      }
      int_override = std::stoi(props.GetProperty(
          PROP_L0_SLOWDOWN_TRIGGER, PROP_L0_SLOWDOWN_TRIGGER_DEFAULT));
      if (int_override != 0) {
        opt->level0_slowdown_writes_trigger = int_override;
      }
      int_override = std::stoi(props.GetProperty(
          PROP_L0_STOP_TRIGGER, PROP_L0_STOP_TRIGGER_DEFAULT));
      if (int_override != 0) {
        opt->level0_stop_writes_trigger = int_override;
      }
      int_override = std::stoi(
          props.GetProperty(PROP_MAX_OPEN_FILES, PROP_MAX_OPEN_FILES_DEFAULT));
      if (int_override != 0) {
        opt->max_open_files = int_override;
      }

      const std::string pipelined_write =
          props.GetProperty(PROP_PIPELINED_WRITE, "");
      if (!pipelined_write.empty()) {
        if (pipelined_write != "true" && pipelined_write != "false") {
          throw utils::Exception(
              "rocksdb.enable_pipelined_write must be true or false");
        }
        opt->enable_pipelined_write = pipelined_write == "true";
      }
      const std::string max_yield_usec =
          props.GetProperty(PROP_WRITE_THREAD_MAX_YIELD_USEC, "");
      if (!max_yield_usec.empty()) {
        opt->write_thread_max_yield_usec = std::stoull(max_yield_usec);
      }
      const std::string slow_yield_usec =
          props.GetProperty(PROP_WRITE_THREAD_SLOW_YIELD_USEC, "");
      if (!slow_yield_usec.empty()) {
        opt->write_thread_slow_yield_usec = std::stoull(slow_yield_usec);
      }
      const std::string wal_bytes_per_sync =
          props.GetProperty(PROP_WAL_BYTES_PER_SYNC, "");
      if (!wal_bytes_per_sync.empty()) {
        opt->wal_bytes_per_sync = std::stoull(wal_bytes_per_sync);
      }

      rocksdb::BlockBasedTableOptions table_options;
      const size_t preset_block_size = std::stoull(
          props.GetProperty(PROP_BLOCK_SIZE, "8192"));
      if (preset_block_size == 0) {
        throw utils::Exception("rocksdb.block_size must be greater than zero");
      }
      const std::string block_align =
          props.GetProperty(PROP_BLOCK_ALIGN, "false");
      if (block_align != "true" && block_align != "false") {
        throw utils::Exception("rocksdb.block_align must be true or false");
      }
      table_options.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10, false));
      table_options.no_block_cache = true;
      table_options.block_cache = nullptr;
      table_options.cache_index_and_filter_blocks = false;
      table_options.block_size = preset_block_size;
      table_options.block_align = block_align == "true";
      opt->table_factory.reset(rocksdb::NewBlockBasedTableFactory(table_options));
      std::cout << "ROCKS_CONFIG preset=meta_direct_nocache direct_reads=1 "
                   "direct_flush_compaction=1 data_block_cache=none "
                   "metadata=index_filter_preloaded_in_table_readers "
                   "foreground_fill_cache=0 block_size="
                << preset_block_size
                << " block_align=" << table_options.block_align << " "
                   "bloom_bits=10 write_buffer_bytes="
                << opt->write_buffer_size
                << " max_write_buffers=" << opt->max_write_buffer_number
                << " min_write_buffers_to_merge="
                << opt->min_write_buffer_number_to_merge
                << " bg_jobs=" << opt->max_background_jobs
                << " max_subcompactions=" << opt->max_subcompactions
                << " target_file_size_bytes=" << opt->target_file_size_base
                << " max_bytes_for_level_base="
                << opt->max_bytes_for_level_base
                << " l0=" << opt->level0_file_num_compaction_trigger << "/"
                << opt->level0_slowdown_writes_trigger << "/"
                << opt->level0_stop_writes_trigger
                << " pipelined_write=" << opt->enable_pipelined_write
                << " write_thread_max_yield_usec="
                << opt->write_thread_max_yield_usec
                << " write_thread_slow_yield_usec="
                << opt->write_thread_slow_yield_usec
                << " wal_bytes_per_sync=" << opt->wal_bytes_per_sync
                << " max_open_files=" << opt->max_open_files
                << " levels=8 level_multiplier=8" << std::endl;
      return;
    }
    const std::string compression_type = props.GetProperty(PROP_COMPRESSION,
                                                           PROP_COMPRESSION_DEFAULT);
    if (compression_type == "no") {
      opt->compression = rocksdb::kNoCompression;
    } else if (compression_type == "snappy") {
      opt->compression = rocksdb::kSnappyCompression;
    } else if (compression_type == "zlib") {
      opt->compression = rocksdb::kZlibCompression;
    } else if (compression_type == "bzip2") {
      opt->compression = rocksdb::kBZip2Compression;
    } else if (compression_type == "lz4") {
      opt->compression = rocksdb::kLZ4Compression;
    } else if (compression_type == "lz4hc") {
      opt->compression = rocksdb::kLZ4HCCompression;
    } else if (compression_type == "xpress") {
      opt->compression = rocksdb::kXpressCompression;
    } else if (compression_type == "zstd") {
      opt->compression = rocksdb::kZSTD;
    } else {
      throw utils::Exception("Unknown compression type");
    }

    int val = std::stoi(props.GetProperty(PROP_MAX_BG_JOBS, PROP_MAX_BG_JOBS_DEFAULT));
    if (val != 0) {
      opt->max_background_jobs = val;
    }
    val = std::stoi(props.GetProperty(PROP_TARGET_FILE_SIZE_BASE, PROP_TARGET_FILE_SIZE_BASE_DEFAULT));
    if (val != 0) {
      opt->target_file_size_base = val;
    }
    val = std::stoi(props.GetProperty(PROP_TARGET_FILE_SIZE_MULT, PROP_TARGET_FILE_SIZE_MULT_DEFAULT));
    if (val != 0) {
      opt->target_file_size_multiplier = val;
    }
    val = std::stoi(props.GetProperty(PROP_MAX_BYTES_FOR_LEVEL_BASE, PROP_MAX_BYTES_FOR_LEVEL_BASE_DEFAULT));
    if (val != 0) {
      opt->max_bytes_for_level_base = val;
    }
    val = std::stoi(props.GetProperty(PROP_WRITE_BUFFER_SIZE, PROP_WRITE_BUFFER_SIZE_DEFAULT));
    if (val != 0) {
      opt->write_buffer_size = val;
    }
    val = std::stoi(props.GetProperty(PROP_MAX_WRITE_BUFFER, PROP_MAX_WRITE_BUFFER_DEFAULT));
    if (val != 0) {
      opt->max_write_buffer_number = val;
    }
    val = std::stoi(props.GetProperty(PROP_MIN_WRITE_BUFFER, "0"));
    if (val != 0) opt->min_write_buffer_number_to_merge = val;
    val = std::stoi(props.GetProperty(PROP_COMPACTION_PRI, PROP_COMPACTION_PRI_DEFAULT));
    if (val != -1) {
      opt->compaction_pri = static_cast<rocksdb::CompactionPri>(val);
    }
    val = std::stoi(props.GetProperty(PROP_MAX_OPEN_FILES, PROP_MAX_OPEN_FILES_DEFAULT));
    if (val != 0) {
      opt->max_open_files = val;
    }

    val = std::stoi(props.GetProperty(PROP_L0_COMPACTION_TRIGGER, PROP_L0_COMPACTION_TRIGGER_DEFAULT));
    if (val != 0) {
      opt->level0_file_num_compaction_trigger = val;
    }
    val = std::stoi(props.GetProperty(PROP_L0_SLOWDOWN_TRIGGER, PROP_L0_SLOWDOWN_TRIGGER_DEFAULT));
    if (val != 0) {
      opt->level0_slowdown_writes_trigger = val;
    }
    val = std::stoi(props.GetProperty(PROP_L0_STOP_TRIGGER, PROP_L0_STOP_TRIGGER_DEFAULT));
    if (val != 0) {
      opt->level0_stop_writes_trigger = val;
    }

    if (props.GetProperty(PROP_USE_DIRECT_WRITE, PROP_USE_DIRECT_WRITE_DEFAULT) == "true") {
      opt->use_direct_io_for_flush_and_compaction = true;
    }
    if (props.GetProperty(PROP_USE_DIRECT_READ, PROP_USE_DIRECT_READ_DEFAULT) == "true") {
      opt->use_direct_reads = true;
    }
    if (props.GetProperty(PROP_USE_MMAP_WRITE, PROP_USE_MMAP_WRITE_DEFAULT) == "true") {
      opt->allow_mmap_writes = true;
    }
    if (props.GetProperty(PROP_USE_MMAP_READ, PROP_USE_MMAP_READ_DEFAULT) == "true") {
      opt->allow_mmap_reads = true;
    }

    rocksdb::BlockBasedTableOptions table_options;
    val = std::stoi(props.GetProperty(PROP_BLOCK_SIZE, "0"));
    if (val != 0) table_options.block_size = val;
    size_t cache_size = std::stoul(props.GetProperty(PROP_CACHE_SIZE, PROP_CACHE_SIZE_DEFAULT));
    if (cache_size > 0) {
      block_cache = rocksdb::NewLRUCache(cache_size);
      table_options.block_cache = block_cache;
    }
#if ROCKSDB_MAJOR < 8
    size_t compressed_cache_size = std::stoul(props.GetProperty(PROP_COMPRESSED_CACHE_SIZE,
                                                                PROP_COMPRESSED_CACHE_SIZE_DEFAULT));
    if (compressed_cache_size > 0) {
      block_cache_compressed = rocksdb::NewLRUCache(compressed_cache_size);
      table_options.block_cache_compressed = block_cache_compressed;
    }
#endif
    int bloom_bits = std::stoul(props.GetProperty(PROP_BLOOM_BITS, PROP_BLOOM_BITS_DEFAULT));
    if (bloom_bits > 0) {
      table_options.filter_policy.reset(rocksdb::NewBloomFilterPolicy(bloom_bits));
    }
    opt->table_factory.reset(rocksdb::NewBlockBasedTableFactory(table_options));

    opt->level_compaction_dynamic_level_bytes =
        props.GetProperty(PROP_DYNAMIC_LEVEL_BYTES, "false") == "true";
    opt->enable_pipelined_write = props.GetProperty(PROP_PIPELINED_WRITE, "false") == "true";

    if (props.GetProperty(PROP_INCREASE_PARALLELISM, PROP_INCREASE_PARALLELISM_DEFAULT) == "true") {
      opt->IncreaseParallelism();
    }
    if (props.GetProperty(PROP_OPTIMIZE_LEVELCOMP, PROP_OPTIMIZE_LEVELCOMP_DEFAULT) == "true") {
      opt->OptimizeLevelStyleCompaction();
    }
    if (props.GetProperty(PROP_SYNC, PROP_SYNC_DEFAULT) == "true") {
      wopt_.sync = true;
    }
  }
}

void RocksdbDB::SerializeRow(const std::vector<Field> &values, std::string &data) {
  for (const Field &field : values) {
    uint32_t len = field.name.size();
    data.append(reinterpret_cast<char *>(&len), sizeof(uint32_t));
    data.append(field.name.data(), field.name.size());
    len = field.value.size();
    data.append(reinterpret_cast<char *>(&len), sizeof(uint32_t));
    data.append(field.value.data(), field.value.size());
  }
}

void RocksdbDB::DeserializeRowFilter(std::vector<Field> &values, const char *p, const char *lim,
                                     const std::vector<std::string> &fields) {
  std::vector<std::string>::const_iterator filter_iter = fields.begin();
  while (p != lim && filter_iter != fields.end()) {
    assert(p < lim);
    uint32_t len = *reinterpret_cast<const uint32_t *>(p);
    p += sizeof(uint32_t);
    std::string field(p, static_cast<const size_t>(len));
    p += len;
    len = *reinterpret_cast<const uint32_t *>(p);
    p += sizeof(uint32_t);
    std::string value(p, static_cast<const size_t>(len));
    p += len;
    if (*filter_iter == field) {
      values.push_back({field, value});
      filter_iter++;
    }
  }
  assert(values.size() == fields.size());
}

void RocksdbDB::DeserializeRowFilter(std::vector<Field> &values, const std::string &data,
                                     const std::vector<std::string> &fields) {
  const char *p = data.data();
  const char *lim = p + data.size();
  DeserializeRowFilter(values, p, lim, fields);
}

void RocksdbDB::DeserializeRow(std::vector<Field> &values, const char *p, const char *lim) {
  while (p != lim) {
    assert(p < lim);
    uint32_t len = *reinterpret_cast<const uint32_t *>(p);
    p += sizeof(uint32_t);
    std::string field(p, static_cast<const size_t>(len));
    p += len;
    len = *reinterpret_cast<const uint32_t *>(p);
    p += sizeof(uint32_t);
    std::string value(p, static_cast<const size_t>(len));
    p += len;
    values.push_back({field, value});
  }
}

void RocksdbDB::DeserializeRow(std::vector<Field> &values, const std::string &data) {
  const char *p = data.data();
  const char *lim = p + data.size();
  DeserializeRow(values, p, lim);
}

DB::Status RocksdbDB::ReadSingle(const std::string &table, const std::string &key,
                                 const std::vector<std::string> *fields,
                                 std::vector<Field> &result) {
  std::string data;
  rocksdb::Status s =
      db_->Get(MetadataResidentDataUncachedReadOptions(), key, &data);
  if (s.IsNotFound()) {
    return kNotFound;
  } else if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Get: ") + s.ToString());
  }
  if (fields != nullptr) {
    DeserializeRowFilter(result, data, *fields);
  } else {
    DeserializeRow(result, data);
    assert(result.size() == static_cast<size_t>(fieldcount_));
  }
  return kOK;
}

DB::Status RocksdbDB::ScanSingle(const std::string &table, const std::string &key, int len,
                                 const std::vector<std::string> *fields,
                                 std::vector<std::vector<Field>> &result) {
  rocksdb::Iterator *db_iter =
      db_->NewIterator(MetadataResidentDataUncachedReadOptions());
  db_iter->Seek(key);
  for (int i = 0; db_iter->Valid() && i < len; i++) {
    std::string data = db_iter->value().ToString();
    result.push_back(std::vector<Field>());
    std::vector<Field> &values = result.back();
    if (fields != nullptr) {
      DeserializeRowFilter(values, data, *fields);
    } else {
      DeserializeRow(values, data);
      assert(values.size() == static_cast<size_t>(fieldcount_));
    }
    db_iter->Next();
  }
  delete db_iter;
  return kOK;
}

DB::Status RocksdbDB::UpdateSingle(const std::string &table, const std::string &key,
                                   std::vector<Field> &values) {
  std::string data;
  // With writeallfields=true the update is already a complete replacement.
  // Avoid manufacturing an extra point read that is not a YCSB operation.
  if (values.size() == static_cast<size_t>(fieldcount_)) {
    SerializeRow(values, data);
    rocksdb::Status s = db_->Put(wopt_, key, data);
    if (!s.ok()) throw utils::Exception(std::string("RocksDB Put: ") + s.ToString());
    return kOK;
  }
  rocksdb::Status s =
      db_->Get(MetadataResidentDataUncachedReadOptions(), key, &data);
  if (s.IsNotFound()) {
    return kNotFound;
  } else if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Get: ") + s.ToString());
  }
  std::vector<Field> current_values;
  DeserializeRow(current_values, data);
  assert(current_values.size() == static_cast<size_t>(fieldcount_));
  for (Field &new_field : values) {
    bool found MAYBE_UNUSED = false;
    for (Field &cur_field : current_values) {
      if (cur_field.name == new_field.name) {
        found = true;
        cur_field.value = new_field.value;
        break;
      }
    }
    assert(found);
  }

  data.clear();
  SerializeRow(current_values, data);
  s = db_->Put(wopt_, key, data);
  if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Put: ") + s.ToString());
  }
  return kOK;
}

DB::Status RocksdbDB::MergeSingle(const std::string &table, const std::string &key,
                                  std::vector<Field> &values) {
  std::string data;
  SerializeRow(values, data);
  rocksdb::Status s = db_->Merge(wopt_, key, data);
  if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Merge: ") + s.ToString());
  }
  return kOK;
}

DB::Status RocksdbDB::InsertSingle(const std::string &table, const std::string &key,
                                   std::vector<Field> &values) {
  std::string data;
  SerializeRow(values, data);
  rocksdb::Status s = db_->Put(wopt_, key, data);
  if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Put: ") + s.ToString());
  }
  return kOK;
}

DB::Status RocksdbDB::DeleteSingle(const std::string &table, const std::string &key) {
  rocksdb::Status s = db_->Delete(wopt_, key);
  if (!s.ok()) {
    throw utils::Exception(std::string("RocksDB Delete: ") + s.ToString());
  }
  return kOK;
}

DB *NewRocksdbDB() {
  return new RocksdbDB;
}

const bool registered = DBFactory::RegisterDB("rocksdb", NewRocksdbDB);

} // ycsbc
