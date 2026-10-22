#pragma once
#include "snapshot_engine.h"
#include "axiom/db.h"
#include "axiom/encoding.h"
#ifdef AXIOM_WORKLOAD_ROCKSDB
#include <rocksdb/utilities/optimistic_transaction_db.h>
#include <rocksdb/utilities/transaction.h>
#else
#include "db_options.h"
#endif

namespace {
// One shared operation/ownership contract for graph and relational drivers.
// Settings are checked before Open. No driver controls internal resources.
class SemanticEngine {
public:
#ifdef AXIOM_WORKLOAD_ROCKSDB
    struct Settings : SnapshotEngine::Settings { bool durable_transactions = false; };
    static Settings BuildSettings(const std::string& path, const Json&, bool production, uint64_t = 0,
                                  bool durable = false) {
        // Same bounded fixture resources and recorded production builder as the
        // snapshot adapter; production ignores these fixture dimensions.
        Settings settings;
        static_cast<SnapshotEngine::Settings&>(settings) = SnapshotEngine::BuildSettings(path, 2, 8u << 20, production);
        settings.durable_transactions = durable;
        return settings;
    }
    static Json Configuration(const Settings& settings) {
        auto config = SnapshotEngine::Configuration(settings);
        if (settings.durable_transactions) { config["wal"] = "on"; config["transaction_sync"] = true; }
        return config;
    }
    static void CheckStorage(const Settings& settings, bool fresh) { SnapshotEngine::CheckStorage(settings, fresh); }
    static void RequireExisting(Settings& settings) { SnapshotEngine::RequireExisting(settings); }
    SemanticEngine(const std::string& path, const Settings& settings, bool transactions = false)
        : fill_cache_(settings.production), durable_transactions_(settings.durable_transactions) {
        if (transactions) {
            Check(Convert(rocksdb::OptimisticTransactionDB::Open(settings.options, path, &transaction_db_)));
            db_.reset(transaction_db_);
        } else {
            rocksdb::DB* db = nullptr;
            Check(Convert(rocksdb::DB::Open(settings.options, path, &db))); db_.reset(db);
        }
    }
    static axiom::Status Convert(const rocksdb::Status& status) {
        if (status.ok()) return {};
        if (status.IsNotFound()) return axiom::Status::NotFound();
        if (status.IsBusy() || status.IsTryAgain()) return axiom::Status::Busy(status.ToString());
        if (status.IsTimedOut()) return axiom::Status::TimedOut(status.ToString());
        if (status.IsAborted()) return axiom::Status::Aborted(status.ToString());
        if (status.IsCorruption()) return axiom::Status::Corruption(status.ToString());
        if (status.IsInvalidArgument()) return axiom::Status::InvalidArgument(status.ToString());
        return axiom::Status::IOError(status.ToString());
    }
    static rocksdb::Slice Bytes(axiom::Slice value) { return {value.empty() ? "" : value.data(), value.size()}; }
    static rocksdb::WriteOptions Writes(bool durable = false, bool sync = false) {
        rocksdb::WriteOptions options; options.disableWAL = !durable; options.sync = durable && sync; return options;
    }
    static axiom::Status Copy(rocksdb::Status status, const std::string& value, std::vector<uint8_t>* output) {
        output->clear(); if (status.ok()) output->assign(value.begin(), value.end()); return Convert(status);
    }
    class Cursor final : public axiom::Iterator {
    public:
        template<class Factory> Cursor(Factory factory, const axiom::ReadOptions& options,
                                      const rocksdb::Snapshot* snapshot, bool fill_cache) {
            read_.snapshot = snapshot; read_.fill_cache = fill_cache;
            if (options.iterate_lower_bound) {
                lower_ = options.iterate_lower_bound->ToString(); lower_slice_ = lower_;
                read_.iterate_lower_bound = &lower_slice_;
            }
            if (options.iterate_upper_bound) {
                upper_ = options.iterate_upper_bound->ToString(); upper_slice_ = upper_;
                read_.iterate_upper_bound = &upper_slice_;
            }
            Require(!options.prefix_same_as_start, "shared cursor uses explicit prefix bounds");
            iterator_.reset(factory(read_));
        }
        void Seek(axiom::Slice key) override { iterator_->Seek(Bytes(key)); }
        void SeekForPrev(axiom::Slice key) override { iterator_->SeekForPrev(Bytes(key)); }
        void SeekToFirst() override { iterator_->SeekToFirst(); }
        void SeekToLast() override { iterator_->SeekToLast(); }
        void Next() override { iterator_->Next(); }
        void Prev() override { iterator_->Prev(); }
        bool Valid() const override { return iterator_->Valid(); }
        axiom::Slice key() const override { const auto key = iterator_->key(); return {key.data(), key.size()}; }
        axiom::Slice value() const override { const auto value = iterator_->value(); return {value.data(), value.size()}; }
        axiom::Status status() const override { return Convert(iterator_->status()); }
    private:
        // Native iterator/read bounds borrow these members until destruction.
        std::string lower_, upper_;
        rocksdb::Slice lower_slice_, upper_slice_;
        rocksdb::ReadOptions read_;
        std::unique_ptr<rocksdb::Iterator> iterator_;
    };
    class Transaction {
    public:
        Transaction(rocksdb::OptimisticTransactionDB& db, bool fill_cache, bool durable)
            : fill_cache_(fill_cache), family_(db.DefaultColumnFamily()) {
            rocksdb::OptimisticTransactionOptions options; options.set_snapshot = true;
            txn_.reset(db.BeginTransaction(Writes(durable, true), options));
        }
        axiom::Status Get(axiom::Slice key, std::vector<uint8_t>* value) {
            std::string bytes; const auto status = txn_->Get(Reads(), Bytes(key), &bytes); return Copy(status, bytes, value);
        }
        axiom::Status MultiGet(const axiom::Slice* keys, size_t count,
                               std::vector<uint8_t>* values, axiom::Status* statuses) {
            if (count == 0) return {};
            if (!keys || !values || !statuses) return axiom::Status::InvalidArgument("null transaction MultiGet array");
            std::vector<rocksdb::Slice> native;
            std::vector<size_t> indices;
            native.reserve(count); indices.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                values[i].clear();
                statuses[i] = axiom::Status::InvalidArgument("invalid transaction key");
                if (keys[i].valid()) { native.push_back(Bytes(keys[i])); indices.push_back(i); }
            }
            if (native.empty()) return {};
            std::vector<rocksdb::PinnableSlice> pinned(native.size());
            std::vector<rocksdb::Status> results(native.size());
            // Native batched overload, with the same snapshot/cache/options as
            // repeated Get. Do not replace this with an adapter-side Get loop.
            txn_->MultiGet(Reads(), family_, native.size(), native.data(), pinned.data(), results.data());
            for (size_t j = 0; j < native.size(); ++j) {
                const auto i = indices[j]; statuses[i] = Convert(results[j]);
                if (statuses[i].ok()) values[i].assign(pinned[j].data(), pinned[j].data() + pinned[j].size());
            }
            return {};
        }
        axiom::Status GetForUpdate(axiom::Slice key, std::vector<uint8_t>* value) {
            std::string bytes; const auto status = txn_->GetForUpdate(Reads(), Bytes(key), &bytes); return Copy(status, bytes, value);
        }
        axiom::Status MultiGetForUpdate(const axiom::Slice* keys, size_t count,
                                        std::vector<uint8_t>* values, axiom::Status* statuses) {
            if (count == 0) return {};
            if (!keys || !values || !statuses) return axiom::Status::InvalidArgument("null transaction MultiGet array");
            // The native null-output overload registers each update read's
            // snapshot validation without performing its I/O. Then use the
            // same native grouped read as MultiGet, including private writes.
            for (size_t i = 0; i < count; ++i) {
                if (!keys[i].valid()) continue;
                const auto status = txn_->GetForUpdate(Reads(), Bytes(keys[i]),
                                                       static_cast<std::string*>(nullptr));
                if (!status.ok()) {
                    const auto failure = Convert(status);
                    for (size_t j = 0; j < count; ++j) { values[j].clear(); statuses[j] = failure; }
                    return failure;
                }
            }
            return MultiGet(keys, count, values, statuses);
        }
        axiom::Status Put(axiom::Slice key, axiom::Slice value) { return Convert(txn_->Put(Bytes(key), Bytes(value))); }
        axiom::Status Delete(axiom::Slice key) { return Convert(txn_->Delete(Bytes(key))); }
        axiom::Status Commit() { return Convert(txn_->Commit()); }
        axiom::Status Rollback() { return Convert(txn_->Rollback()); }
        std::unique_ptr<axiom::Iterator> NewIterator(const axiom::ReadOptions& options = {}) {
            return std::make_unique<Cursor>([&](const auto& read) { return txn_->GetIterator(read); },
                                            options, txn_->GetSnapshot(), fill_cache_);
        }
    private:
        rocksdb::ReadOptions Reads() const {
            rocksdb::ReadOptions read; read.snapshot = txn_->GetSnapshot(); read.fill_cache = fill_cache_; return read;
        }
        bool fill_cache_;
        rocksdb::ColumnFamilyHandle* family_;
        std::unique_ptr<rocksdb::Transaction> txn_;
    };
    std::unique_ptr<Transaction> BeginTransaction() {
        Require(transaction_db_ != nullptr, "transaction workload must open the transaction API");
        return std::make_unique<Transaction>(*transaction_db_, fill_cache_, durable_transactions_);
    }
    axiom::Status Put(axiom::Slice key, axiom::Slice value) { return Convert(db_->Put(Writes(durable_transactions_), Bytes(key), Bytes(value))); }
    axiom::Status Get(axiom::Slice key, std::vector<uint8_t>* value) {
        rocksdb::ReadOptions read; read.fill_cache = fill_cache_;
        std::string bytes; const auto status = db_->Get(read, Bytes(key), &bytes); return Copy(status, bytes, value);
    }
    std::unique_ptr<axiom::Iterator> NewIterator(const axiom::ReadOptions& options = {}) {
        return std::make_unique<Cursor>([&](const auto& read) { return db_->NewIterator(read); }, options, nullptr, fill_cache_);
    }
    void Flush() { rocksdb::FlushOptions options; options.wait = true; Check(Convert(db_->Flush(options))); }
    void Close() { Check(Convert(db_->Close())); db_.reset(); transaction_db_ = nullptr; }
    Json ReadService() const { return Json::object(); } // No equivalent enabled Rocks counters.
    Json Resources() {
        Json result;
        for (const auto& property : {"rocksdb.num-snapshots", "rocksdb.size-all-mem-tables",
             "rocksdb.estimate-table-readers-mem", "rocksdb.live-sst-files-size", "rocksdb.total-sst-files-size",
             "rocksdb.estimate-pending-compaction-bytes", "rocksdb.background-errors"}) {
            uint64_t value = 0; Require(db_->GetIntProperty(property, &value), "RocksDB property missing"); result[property] = value;
        }
        if (transaction_db_) {
            rocksdb::OptimisticTransactionDBOptions transaction;
            result["transaction_validation_policy"] = int(transaction.validate_policy);
            result["transaction_lock_buckets"] = transaction.occ_lock_buckets;
        }
        return result;
    }
private:
    std::unique_ptr<rocksdb::DB> db_;
    rocksdb::OptimisticTransactionDB* transaction_db_ = nullptr; // db_ owns this wrapper when enabled.
    bool fill_cache_;
    bool durable_transactions_;
#else
    struct Settings {
        axiom::Options options;
        axiom::storage::Options storage;
        axiom::DatabaseConfig resolved;
        std::string storage_root;
        uint64_t pool_capacity = 0;
        bool durable_transactions = false;
    };
    static Settings BuildSettings(const std::string& path, const Json& recorded, bool production, uint64_t pool_capacity = 0,
                                  bool durable = false) {
        Settings settings;
        settings.storage_root = path;
        settings.durable_transactions = durable;
        auto& options = settings.options; options.disable_wal = !durable;
        if (production) {
            // Resource values come only from the recorded profile. The same
            // mapper used by DB::Open resolves all remaining engine fields.
            options.memory_budget_bytes = recorded.at("memtable_bytes");
            options.memtable_bytes = recorded.at("write_buffer_bytes");
            options.memtable_shards = recorded.at("memtable_shards");
            options.adaptive_memtable_shards = recorded.at("adaptive_memtable_shards");
            options.flush_threads = recorded.at("flush_threads");
            options.compaction_threads = recorded.at("compaction_threads");
            options.merge_partitions = recorded.at("merge_partitions");
            options.k_l0 = recorded.at("k_l0"); options.k_general = recorded.at("k_general");
            options.l0_generations = recorded.at("l0_max_generations");
            options.routing_bits = recorded.at("routing_initial_bits");
            options.routing_lookahead_bits = recorded.at("routing_lookahead_bits");
            options.routing_fill_target = recorded.at("routing_fill_target");
            options.align_small_records = recorded.at("align_small_records");
            Require(recorded.at("storage_backend") == "raw", "recorded Axiom backend is not raw");
            settings.storage = {axiom::storage::Backend::RawDevice, recorded.at("storage_path").get<std::string>()};
            const auto logical = std::filesystem::absolute(path).lexically_normal();
            Require(logical.has_filename() && !logical.parent_path().empty() && pool_capacity,
                    "production namespace and recorded pool capacity are required");
            settings.storage_root = logical.parent_path().string(); settings.pool_capacity = pool_capacity;
        } else {
            // Existing checkpoint/transaction correctness fixture profile.
            options.memory_budget_bytes = 8u << 20; options.memtable_bytes = 256u << 10;
            options.memtable_shards = 2; options.adaptive_memtable_shards = false;
            options.flush_threads = 2; options.compaction_threads = 2;
            options.k_l0 = 2; options.k_general = 2; options.routing_bits = 12;
        }
        Check(axiom::BuildPublicDatabaseConfig(options, path, &settings.resolved));
        // The mount is owned outside the public DB, just as in the existing
        // pool correctness fixtures. It covers all facade storage operations.
        settings.resolved.storage = settings.storage;
        return settings;
    }
    static Json Configuration(const Settings& settings) {
        auto config = SnapshotEngine::Configuration(settings.resolved);
        if (settings.durable_transactions) config["transaction_sync"] = true;
        return config;
    }
    static void CheckStorage(const Settings& settings, bool fresh) {
        if (settings.storage.backend == axiom::storage::Backend::Directory) {
            SnapshotEngine::CheckStorage(settings.resolved, fresh); return;
        }
        axiom::storage::Mount mount(settings.storage_root, settings.storage);
        Require(mount.stats().capacity_bytes == settings.pool_capacity, "raw pool capacity differs from recorded profile");
        // Keep the retained root database intact and allocate only a new child
        // namespace. Never format or demand that the entire shared pool is empty.
        for (const auto* name : {"layout.meta", "trlmap_layout.log"})
            Require(axiom::storage::fs::is_regular_file(settings.storage_root + "/" + name), "retained root metadata missing");
        if (fresh) Require(!axiom::storage::fs::exists(settings.resolved.data_directory), "workload namespace already exists");
        else Require(axiom::storage::fs::is_regular_file(settings.resolved.data_directory + "/CFREGISTRY"), "workload namespace missing");
    }
    static void RequireExisting(Settings& settings) { settings.options.create_if_missing = false; }
    SemanticEngine(const std::string& path, const Settings& settings, bool transactions = false)
        : mount_(std::make_unique<axiom::storage::Mount>(settings.storage_root, settings.storage)),
          durable_transactions_(settings.durable_transactions) {
        (void)transactions; // Axiom enables transaction tracking only for active transactions.
        Check(axiom::DB::Open(settings.options, path, &db_));
    }
    using Transaction = axiom::Transaction;
    std::unique_ptr<Transaction> BeginTransaction() {
        std::unique_ptr<Transaction> transaction;
        axiom::WriteOptions writes; writes.sync = durable_transactions_;
        Check(db_->BeginTransaction(writes, {}, &transaction)); return transaction;
    }
    axiom::Status Put(axiom::Slice key, axiom::Slice value) { return db_->Put({}, key, value); }
    axiom::Status Get(axiom::Slice key, std::vector<uint8_t>* value) { return db_->Get({}, key, value); }
    std::unique_ptr<axiom::Iterator> NewIterator(const axiom::ReadOptions& options = {}) { return db_->NewIterator(options); }
    void Flush() { Check(db_->Flush()); }
    void Close() { Check(db_->Close()); db_.reset(); mount_.reset(); }
    Json ReadService() const {
        std::string text; Require(db_->GetProperty("axiom.read-service", &text), "read service unavailable");
        return Json::parse(text);
    }
    Json Resources() {
        std::string text; Require(db_->GetProperty("axiom.stats", &text), "Axiom stats unavailable");
        auto result = Json::parse(text);
        const auto pool = mount_->stats();
        if (pool.capacity_bytes) {
            result["shared_pool_allocated_bytes"] = pool.allocated_bytes;
            result["shared_pool_peak_allocated_bytes"] = pool.peak_allocated_bytes;
            result["shared_pool_capacity_bytes"] = pool.capacity_bytes;
        }
        return result;
    }
private:
    std::unique_ptr<axiom::storage::Mount> mount_; // Outlives every DB I/O owner.
    std::unique_ptr<axiom::DB> db_;
    bool durable_transactions_;
#endif
};
}
