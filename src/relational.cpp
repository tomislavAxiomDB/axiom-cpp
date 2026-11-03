#include "axiom/relational.h"
#include "axiom/encoding.h"
#include "relational_codec.h"
#include <algorithm>
#include <array>
#include <absl/container/flat_hash_map.h>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <string_view>
#include <thread>
#include <utility>

namespace axiom::relational {
namespace {
// Parallel backfill records, beside the index's progress key: one durable range
// plan, then one cursor per range ('C' + last copied row key, or 'D' when done).
std::string BackfillPlanKey(const std::string& progress) { return progress + 'p'; }
std::string BackfillRangeKey(const std::string& progress, uint32_t range) {
    auto key = progress + 'r';
    for (int shift = 24; shift >= 0; shift -= 8) key.push_back(static_cast<char>(range >> shift));
    return key;
}
void AppendLength(std::string* out, size_t size) {
    for (int shift = 24; shift >= 0; shift -= 8) out->push_back(static_cast<char>(size >> shift));
}
bool ReadLength(std::string_view* in, size_t* size) {
    if (in->size() < 4) return false;
    *size = 0; for (int n = 0; n < 4; ++n) *size = *size << 8 | static_cast<uint8_t>((*in)[n]);
    in->remove_prefix(4); return true;
}
bool ParsePlan(const std::vector<uint8_t>& value, std::vector<std::string>* bounds) {
    std::string_view in(reinterpret_cast<const char*>(value.data()), value.size()); size_t count = 0;
    if (!ReadLength(&in, &count)) return false;
    for (size_t n = 0; n < count; ++n) {
        size_t size = 0; if (!ReadLength(&in, &size) || in.size() < size) return false;
        bounds->emplace_back(in.substr(0, size)); in.remove_prefix(size);
    }
    return in.empty();
}
using namespace detail;
using Json = nlohmann::json;
constexpr const char* kFamily = "axiom.relational.v1";
struct IndexLayout {
    Index definition;
    std::vector<uint32_t> suffix, covered;
    ValueLayout value;
    bool compact_owner = false;
};
struct TableLayout {
    Schema schema;
    uint64_t generation = 1;
    unsigned storage_format = 2;
    std::vector<uint32_t> all;
    // Only non-primary fields needed to maintain an old index/FK image.
    // Primary fields are reconstructed from the checked mutation key.
    std::vector<uint32_t> before_columns;
    ValueLayout value;
    std::vector<IndexLayout> indexes;
    void Compile() {
        all = AllColumns(schema); indexes.clear(); before_columns.clear();
        std::vector<uint32_t> stored;
        for (auto column : all)
            if (std::find(schema.primary_key.begin(), schema.primary_key.end(), column) == schema.primary_key.end()) stored.push_back(column);
        value.Compile(schema, stored);
        for (const auto& definition : schema.indexes) {
            IndexLayout index; index.definition = definition; index.covered = definition.columns;
            for (auto ordinal : schema.primary_key)
                if (std::find(index.covered.begin(), index.covered.end(), ordinal) == index.covered.end()) {
                    index.suffix.push_back(ordinal); index.covered.push_back(ordinal);
                }
            index.covered.insert(index.covered.end(), definition.include.begin(), definition.include.end());
            index.value.Compile(schema, definition.include);
            index.compact_owner = storage_format == 2 && definition.include.empty();
            indexes.push_back(std::move(index));
        }
        for (const auto& index : indexes)
            before_columns.insert(before_columns.end(), index.covered.begin(), index.covered.end());
        for (const auto& key : schema.foreign_keys)
            before_columns.insert(before_columns.end(), key.columns.begin(), key.columns.end());
        std::sort(before_columns.begin(), before_columns.end());
        before_columns.erase(std::unique(before_columns.begin(), before_columns.end()), before_columns.end());
        before_columns.erase(std::remove_if(before_columns.begin(), before_columns.end(), [&](auto column) {
            return std::find(schema.primary_key.begin(), schema.primary_key.end(), column) != schema.primary_key.end();
        }), before_columns.end());
    }
};
struct Garbage { TableId table; uint64_t index; unsigned storage_format = 1; };
// Copies start unowned: enable_shared_from_this never copies its owner.
struct Catalog : std::enable_shared_from_this<Catalog> {
    uint64_t format = 1;
    uint64_t next_table = 1, next_index = 1;
    std::map<TableId, std::shared_ptr<const TableLayout>> tables;
    std::vector<Garbage> garbage;
    struct Reference { TableId child, parent; size_t ordinal; uint64_t parent_index, child_index; };
    std::map<TableId, std::vector<Reference>> incoming, outgoing;
};
bool StartsWith(const std::vector<uint32_t>& columns, const std::vector<uint32_t>& prefix) {
    return columns.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), columns.begin());
}
Status CompileReferences(Catalog* catalog) {
    catalog->incoming.clear(); catalog->outgoing.clear();
    for (const auto& [child_id, child] : catalog->tables) {
        for (size_t n = 0; n < child->schema.foreign_keys.size(); ++n) {
            const auto& key = child->schema.foreign_keys[n];
            const auto found = catalog->tables.find(key.referenced_table);
            if (found == catalog->tables.end()) return Status::InvalidArgument("foreign-key parent table missing: " + key.name);
            const auto& parent = found->second->schema;
            if (key.columns.size() != key.referenced_columns.size() || key.columns.empty())
                return Status::InvalidArgument("foreign-key arity differs: " + key.name);
            for (size_t c = 0; c < key.columns.size(); ++c)
                if (key.referenced_columns[c] >= parent.columns.size() ||
                    child->schema.columns[key.columns[c]].type != parent.columns[key.referenced_columns[c]].type)
                    return Status::InvalidArgument("foreign-key column types differ: " + key.name);
            uint64_t parent_index = UINT64_MAX, child_index = UINT64_MAX;
            if (parent.primary_key == key.referenced_columns) parent_index = 0;
            else for (const auto& index : parent.indexes)
                if (index.unique && index.state == IndexState::kReady && index.columns == key.referenced_columns) {
                    parent_index = index.id; break;
                }
            if (StartsWith(child->schema.primary_key, key.columns)) child_index = 0;
            else for (const auto& index : child->schema.indexes)
                if (index.state == IndexState::kReady && StartsWith(index.columns, key.columns)) {
                    child_index = index.id; break;
                }
            if (parent_index == UINT64_MAX) return Status::InvalidArgument("foreign-key target requires a ready unique key: " + key.name);
            if (child_index == UINT64_MAX) return Status::InvalidArgument("foreign-key child requires a ready index prefix: " + key.name);
            Catalog::Reference reference{child_id, key.referenced_table, n, parent_index, child_index};
            catalog->incoming[key.referenced_table].push_back(reference);
            catalog->outgoing[child_id].push_back(reference);
        }
    }
    return {};
}
template<class F> Status Guard(F&& work) {
    try { return work(); }
    catch (const std::bad_alloc&) { return Status::Busy("relational allocation failed"); }
    catch (const std::length_error&) { return Status::InvalidArgument("relational object exceeds size limit"); }
    catch (const std::system_error& e) { return Status::FromError(e.code()); }
}
Json EncodeSchema(const TableLayout& table) {
    Json value{{"name", table.schema.name}, {"generation", table.generation}, {"storage_format", table.storage_format},
               {"primary", table.schema.primary_key}, {"columns", Json::array()}, {"indexes", Json::array()}};
    for (const auto& column : table.schema.columns)
        value["columns"].push_back({{"name", column.name}, {"type", unsigned(column.type)}, {"nullable", column.nullable}});
    for (const auto& index : table.schema.indexes)
        value["indexes"].push_back({{"id", index.id}, {"name", index.name}, {"columns", index.columns},
            {"include", index.include}, {"unique", index.unique}, {"nulls_distinct", index.nulls_distinct}, {"state", unsigned(index.state)}});
    if (!table.schema.foreign_keys.empty()) {
        value["foreign_keys"] = Json::array();
        for (const auto& key : table.schema.foreign_keys)
            value["foreign_keys"].push_back({{"name", key.name}, {"columns", key.columns},
                {"referenced_table", key.referenced_table}, {"referenced_columns", key.referenced_columns}});
    }
    return value;
}
std::string EncodeCatalog(const Catalog& catalog) {
    Json root{{"format", catalog.format}, {"next_table", catalog.next_table}, {"next_index", catalog.next_index},
              {"tables", Json::array()}, {"garbage", Json::array()}};
    for (const auto& [id, table] : catalog.tables) { auto value = EncodeSchema(*table); value["id"] = id; root["tables"].push_back(std::move(value)); }
    for (const auto& garbage : catalog.garbage) root["garbage"].push_back({{"table", garbage.table}, {"index", garbage.index}, {"storage_format", garbage.storage_format}});
    return root.dump();
}
uint64_t CatalogNumber(const Json& value, uint64_t maximum = UINT64_MAX) {
    if (!value.is_number_unsigned() || value.get<uint64_t>() > maximum)
        throw std::invalid_argument("invalid catalog integer");
    return value.get<uint64_t>();
}
const Json& CatalogArray(const Json& value) {
    if (!value.is_array()) throw std::invalid_argument("invalid catalog array");
    return value;
}
std::vector<uint32_t> CatalogColumns(const Json& value) {
    std::vector<uint32_t> result;
    for (const auto& ordinal : CatalogArray(value))
        result.push_back(static_cast<uint32_t>(CatalogNumber(ordinal, UINT32_MAX)));
    return result;
}
Status DecodeCatalog(Slice bytes, std::shared_ptr<const Catalog>* output) {
    try {
        const auto root = Json::parse(bytes.data(), bytes.data() + bytes.size());
        const auto format = CatalogNumber(root.at("format"));
        if (format < 1 || format > 3) return Status::NotSupported("relational catalog version");
        auto catalog = std::make_shared<Catalog>();
        catalog->format = format;
        if (!root.at("next_table").is_number_unsigned() || !root.at("next_index").is_number_unsigned())
            return Status::Corruption("invalid relational catalog identifiers");
        catalog->next_table = root.at("next_table"); catalog->next_index = root.at("next_index");
        if (!catalog->next_table || !catalog->next_index) return Status::Corruption("exhausted relational catalog identifiers");
        std::set<std::string> names; std::set<uint64_t> index_ids;
        for (const auto& value : CatalogArray(root.at("tables"))) {
            if (!value.at("id").is_number_unsigned() || !value.at("generation").is_number_unsigned()) return Status::Corruption("invalid table identifier");
            const TableId id = value.at("id"); auto table = std::make_shared<TableLayout>();
            table->storage_format = value.contains("storage_format") ? CatalogNumber(value.at("storage_format"), 2) : 1;
            if (!table->storage_format || (table->storage_format == 2 && format != 3))
                return Status::Corruption("compact layout requires catalog version 3");
            table->generation = value.at("generation"); table->schema.name = value.at("name");
            table->schema.primary_key = CatalogColumns(value.at("primary"));
            for (const auto& field : CatalogArray(value.at("columns"))) {
                const auto type = CatalogNumber(field.at("type"), unsigned(Type::kBytes));
                table->schema.columns.push_back({field.at("name"), static_cast<Type>(type), field.at("nullable")});
            }
            for (const auto& item : CatalogArray(value.at("indexes"))) {
                if (!item.at("id").is_number_unsigned()) return Status::Corruption("invalid index identifier");
                Index index; index.id = item.at("id"); index.name = item.at("name");
                index.columns = CatalogColumns(item.at("columns"));
                index.include = CatalogColumns(item.at("include"));
                index.unique = item.at("unique"); index.nulls_distinct = item.at("nulls_distinct");
                const auto state = CatalogNumber(item.at("state"), unsigned(IndexState::kReady));
                if (index.id >= catalog->next_index || !index_ids.insert(index.id).second)
                    return Status::Corruption("invalid relational index state/identity");
                index.state = static_cast<IndexState>(state); table->schema.indexes.push_back(std::move(index));
            }
            if (value.contains("foreign_keys")) {
                if (format < 2) return Status::Corruption("foreign keys require catalog version 2 or newer");
                for (const auto& item : CatalogArray(value.at("foreign_keys")))
                    table->schema.foreign_keys.push_back({item.at("name"), CatalogColumns(item.at("columns")),
                        CatalogNumber(item.at("referenced_table")), CatalogColumns(item.at("referenced_columns"))});
            }
            const auto valid = ValidateSchema(table->schema, true);
            if (!valid.ok() || !id || id >= catalog->next_table || !table->generation || !names.insert(table->schema.name).second)
                return Status::Corruption("invalid relational table schema");
            table->Compile();
            if (!catalog->tables.emplace(id, std::move(table)).second) return Status::Corruption("duplicate relational table ID");
        }
        for (const auto& item : CatalogArray(root.at("garbage"))) {
            if (!item.at("table").is_number_unsigned() || !item.at("index").is_number_unsigned()) return Status::Corruption("invalid relational reclamation record");
            Garbage garbage{item.at("table"), item.at("index")};
            garbage.storage_format = item.contains("storage_format") ? CatalogNumber(item.at("storage_format"), 2) : 1;
            if (!garbage.storage_format || (garbage.storage_format == 2 && format != 3))
                return Status::Corruption("invalid reclamation storage format");
            if (!garbage.table || garbage.table >= catalog->next_table || garbage.index >= catalog->next_index)
                return Status::Corruption("invalid relational reclamation range");
            const auto table = catalog->tables.find(garbage.table);
            if (table != catalog->tables.end()) {
                if (garbage.storage_format != table->second->storage_format) return Status::Corruption("reclamation layout differs from table");
                if (!garbage.index) return Status::Corruption("live table in reclamation queue");
                for (const auto& index : table->second->indexes) if (index.definition.id == garbage.index)
                    return Status::Corruption("live index in reclamation queue");
            }
            catalog->garbage.push_back(garbage);
        }
        auto references = CompileReferences(catalog.get());
        if (!references.ok()) return Status::Corruption(references.ToString());
        *output = std::move(catalog); return {};
    } catch (const Json::exception&) { return Status::Corruption("malformed relational catalog"); }
      catch (const std::invalid_argument&) { return Status::Corruption("invalid relational catalog field"); }
}
Status RowKey(TableId id, const TableLayout& table, const Row& primary, std::string* output) {
    std::string tuple; auto status = EncodeTuple(table.schema, table.schema.primary_key, primary, true, &tuple);
    if (!status.ok()) return status;
    *output = RowPrefix(id, table.storage_format) + tuple; return {};
}
Status PrimaryFromKey(TableId id, const TableLayout& table, Slice key, Row* primary) {
    const auto prefix = RowPrefix(id, table.storage_format);
    if (key.size() < prefix.size() || key.view().substr(0, prefix.size()) != prefix)
        return Status::Corruption("row key escaped table prefix");
    size_t at = prefix.size(); auto status = DecodeTuple(table.schema, table.schema.primary_key, key, &at, primary);
    if (!status.ok()) return status;
    return at == key.size() ? Status::OK() : Status::Corruption("trailing primary key bytes");
}
Status StoredRow(const TableLayout& table, const Row& primary, Slice bytes, Row* output) {
    Row row;
    if (table.storage_format == 1) {
        auto status = DecodeRow(table.schema, table.all, bytes, &row); if (!status.ok()) return status;
        for (size_t n = 0; n < primary.size(); ++n)
            if (row[table.schema.primary_key[n]] != primary[n]) return Status::Corruption("relational primary key differs from row");
    } else {
        row.resize(table.schema.columns.size());
        for (size_t n = 0; n < primary.size(); ++n) {
            auto& value = row[table.schema.primary_key[n]]; value = primary[n];
            if (auto* number = std::get_if<double>(&value); number && *number == 0) *number = 0; // canonical +0
        }
        auto status = DecodeValue(table.schema, table.value, bytes, &row); if (!status.ok()) return status;
    }
    *output = std::move(row); return {};
}
struct IndexImage { std::string key, value, owner; bool unique; };
Status Image(TableId id, const TableLayout& table, const IndexLayout& index, const Row& row, IndexImage* image) {
    const auto fields = Select(row, index.definition.columns);
    std::string tuple, suffix, included;
    auto status = EncodeTuple(table.schema, index.definition.columns, fields, true, &tuple);
    if (status.ok()) status = EncodeTuple(table.schema, index.suffix, Select(row, index.suffix), true, &suffix);
    if (status.ok()) status = table.storage_format == 2 ? EncodeValue(table.schema, index.value, row, &included) :
        EncodeRow(table.schema, index.definition.include, Select(row, index.definition.include), &included);
    if (!status.ok()) return status;
    image->unique = index.definition.unique && !(index.definition.nulls_distinct && HasNull(fields));
    image->key = IndexPrefix(id, index.definition.id, table.storage_format) + tuple; image->owner = suffix;
    image->value.clear();
    if (image->unique) {
        if (suffix.size() > UINT32_MAX) return Status::InvalidArgument("primary key exceeds index format limit");
        if (!index.compact_owner) AppendNumber(&image->value, suffix.size(), 4);
        image->value += suffix;
    } else image->key += suffix;
    image->value += included; return {};
}
Status Owner(const IndexLayout& index, Slice bytes, std::string* owner) {
    if (index.compact_owner) { *owner = bytes.ToString(); return {}; }
    size_t at = 0; uint64_t length;
    if (!ReadNumber(bytes, &at, 4, &length) || length > bytes.size() - at) return Status::Corruption("malformed unique-index owner");
    owner->assign(bytes.data() + at, static_cast<size_t>(length)); return {};
}
Status Bound(const TableLayout& table, const std::vector<uint32_t>& columns, const std::string& prefix,
             const std::optional<Row>& fields, bool successor, bool upper, std::string* result) {
    if (!fields) { *result = upper ? *encoding::PrefixSuccessor(prefix) : prefix; return {}; }
    std::string tuple; auto status = EncodeTuple(table.schema, columns, *fields, false, &tuple);
    if (!status.ok()) return status;
    *result = prefix + tuple;
    if (successor) *result = *encoding::PrefixSuccessor(*result);
    return {};
}
} // namespace

// Schema readers never wait for schema changes. A reader is in flight only
// while it reads the published catalog (Commit: while it validates against it
// and publishes). A schema change installs its catalog, then waits only for the
// readers already in flight -- a grace period. Readers entering meanwhile use
// the next epoch, see the new catalog and are not waited for.
class SchemaEpoch {
public:
    class Reader {
    public:
        explicit Reader(std::atomic<int64_t>* count) : count_(count) {}
        Reader(Reader&& other) noexcept : count_(std::exchange(other.count_, nullptr)) {}
        Reader(const Reader&) = delete;
        Reader& operator=(const Reader&) = delete;
        Reader& operator=(Reader&&) = delete;
        ~Reader() { if (count_) count_->fetch_sub(1, std::memory_order_release); }
    private:
        std::atomic<int64_t>* count_;
    };
    Reader Enter() {
        auto& counts = stripes_[Stripe()].count;
        for (;;) {
            // An entry counts only if the epoch is unchanged after the increment:
            // Synchronize then observes it, or the reader retries in the new epoch.
            const uint64_t epoch = epoch_.load(std::memory_order_seq_cst);
            counts[epoch & 1].fetch_add(1, std::memory_order_seq_cst);
            if (epoch_.load(std::memory_order_seq_cst) == epoch) return Reader(&counts[epoch & 1]);
            counts[epoch & 1].fetch_sub(1, std::memory_order_release);
        }
    }
    void Synchronize() {
        std::lock_guard<std::mutex> one(synchronize_);
        const uint64_t epoch = epoch_.fetch_add(1, std::memory_order_seq_cst);
        for (auto& stripe : stripes_)
            while (stripe.count[epoch & 1].load(std::memory_order_acquire) != 0) std::this_thread::yield();
    }
private:
    static constexpr size_t kStripes = 64;
    static size_t Stripe() {
        static std::atomic<size_t> next{0};
        thread_local const size_t stripe = next.fetch_add(1, std::memory_order_relaxed) % kStripes;
        return stripe;
    }
    struct alignas(64) Counts { std::atomic<int64_t> count[2]{}; };
    std::array<Counts, kStripes> stripes_{};
    std::atomic<uint64_t> epoch_{0};
    std::mutex synchronize_;
};

struct Database::Impl {
    std::unique_ptr<axiom::DB> db;
    std::unique_ptr<ColumnFamilyHandle> family;
    // Schema changes serialize on schema_writer, which data transactions never
    // take, and own the catalog through `catalog`. Readers load `live` inside a
    // SchemaEpoch reader; a replaced catalog stays alive until a grace period.
    std::mutex schema_writer;
    SchemaEpoch readers;
    std::shared_ptr<const Catalog> catalog;                // schema_writer
    std::vector<std::shared_ptr<const Catalog>> retired;   // schema_writer
    std::atomic<const Catalog*> live{nullptr};
    std::atomic<bool> closed{false}, failed{false};
    Status catalog_error; // written once, before `failed`
    WriteOptions administration;
    std::function<void()> commit_test_hook;
    Status Ready() const {
        if (closed.load(std::memory_order_acquire)) return Status::ShutdownInProgress("relational database closed");
        return failed.load(std::memory_order_acquire) ? catalog_error : Status::OK();
    }
    // The published catalog; valid while the caller's SchemaEpoch reader lives.
    const Catalog& Live() const { return *live.load(std::memory_order_acquire); }
    // schema_writer held: durably installs `next`. grace: a table's generation
    // changed, so wait until no commit validated against the previous catalog
    // can still publish. Otherwise the previous catalog is retired and freed by
    // a later grace period; no reader waits and this waits for none.
    Status Publish(std::shared_ptr<Catalog> next, bool grace, const std::optional<std::string>& progress = {}) {
        std::unique_ptr<axiom::Transaction> transaction;
        auto status = CompileReferences(next.get()); if (!status.ok()) return status;
        status = db->BeginTransaction(administration, {}, &transaction);
        if (!status.ok()) return status;
        const auto bytes = EncodeCatalog(*next);
        status = transaction->Put(*family, CatalogKey(), bytes);
        if (status.ok() && progress) status = transaction->Put(*family, *progress, "");
        if (status.ok()) status = transaction->Commit();
        if (!status.ok()) {
            if (!failed.load(std::memory_order_relaxed)) { catalog_error = status; failed.store(true, std::memory_order_release); }
            return status;
        }
        if (catalog) retired.push_back(std::move(catalog));
        catalog = std::move(next); live.store(catalog.get(), std::memory_order_release);
        if (grace) { readers.Synchronize(); retired.clear(); }
        return {};
    }
    Status Reclaim() {
        std::vector<Garbage> pending;
        { std::lock_guard<std::mutex> writer(schema_writer); auto status = Ready(); if (!status.ok()) return status; pending = catalog->garbage; }
        for (const auto garbage : pending) {
            std::vector<std::string> prefixes;
            if (garbage.index) prefixes.push_back(IndexPrefix(garbage.table, garbage.index, garbage.storage_format));
            else {
                prefixes.push_back(RowPrefix(garbage.table, garbage.storage_format));
                prefixes.push_back(IndexTablePrefix(garbage.table, garbage.storage_format));
                prefixes.push_back(ProgressTablePrefix(garbage.table, garbage.storage_format));
            }
            for (const auto& prefix : prefixes) {
                const auto limit = encoding::PrefixSuccessor(prefix);
                const auto status = db->DeleteRange(administration, *family, prefix, *limit);
                if (!status.ok()) return status;
            }
            if (garbage.index) {
                // Point deletes of the progress key and the parallel backfill's plan and
                // range cursors beside it, as for the progress key alone before.
                const auto key = ProgressKey(garbage.table, garbage.index, garbage.storage_format);
                std::vector<uint8_t> plan; std::vector<std::string> bounds;
                auto status = db->Get(ReadOptions{}, *family, BackfillPlanKey(key), &plan);
                if (status.ok()) { if (!ParsePlan(plan, &bounds)) return Status::Corruption("malformed index build plan"); }
                else if (!status.IsNotFound()) return status;
                for (uint32_t range = 0; range < bounds.size(); ++range) {
                    status = db->Delete(administration, *family, BackfillRangeKey(key, range)); if (!status.ok()) return status;
                }
                for (const auto& done : {BackfillPlanKey(key), key}) { status = db->Delete(administration, *family, done); if (!status.ok()) return status; }
            }
            std::lock_guard<std::mutex> writer(schema_writer); auto status = Ready(); if (!status.ok()) return status;
            auto next = std::make_shared<Catalog>(*catalog);
            next->garbage.erase(std::remove_if(next->garbage.begin(), next->garbage.end(), [&](const auto& x) {
                return x.table == garbage.table && x.index == garbage.index;
            }), next->garbage.end());
            status = Publish(next, false); if (!status.ok()) return status;
        }
        return {};
    }
};

struct Transaction::Impl {
    std::shared_ptr<Database::Impl> db;
    std::shared_ptr<const Catalog> catalog;
    std::unique_ptr<axiom::Transaction> transaction;
    std::map<TableId, uint64_t> touched;
    struct Observation {
        bool exists = false, protected_key = false;
        Row before;
    };
    // Only actual point/batch reads admit observations. Writes refresh existing
    // entries but never populate this cache; native private writes already
    // retain newly inserted rows. No full payload cache or streamed cursor rows.
    absl::flat_hash_map<std::string, Observation> observed;
    Status failure;
    std::vector<Status> savepoints;
    bool done = false;
    Status Ready() const {
        if (done) return Status::Aborted("relational transaction has ended");
        if (db->closed.load(std::memory_order_acquire)) return Status::ShutdownInProgress("relational database closed");
        return failure;
    }
    Status Table(TableId id, std::shared_ptr<const TableLayout>* table) {
        auto status = Ready(); if (!status.ok()) return status;
        const auto found = catalog->tables.find(id);
        if (found == catalog->tables.end()) return Status::NotFound("relational table");
        *table = found->second; touched.emplace(id, found->second->generation); return {};
    }
    void Refresh(Observation& observation, const TableLayout& table, const Row* row, bool protected_key) {
        Row before;
        if (row && !table.before_columns.empty()) before = Select(*row, table.before_columns);
        observation.exists = row != nullptr;
        observation.protected_key |= protected_key;
        observation.before = std::move(before);
    }
    void RememberRead(std::string key, const TableLayout& table, const Row* row, bool protected_key) {
        Observation next;
        Refresh(next, table, row, protected_key);
        const auto previous = observed.find(key);
        if (previous != observed.end()) next.protected_key |= previous->second.protected_key;
        observed.insert_or_assign(std::move(key), std::move(next));
    }
    void Before(TableId id, const TableLayout& table, const Row& primary,
                const Observation& observation, Row* row) const {
        if (table.indexes.empty() && table.schema.foreign_keys.empty() && !catalog->incoming.count(id)) return;
        row->resize(table.schema.columns.size());
        for (size_t n = 0; n < primary.size(); ++n) (*row)[table.schema.primary_key[n]] = primary[n];
        for (size_t n = 0; n < table.before_columns.size(); ++n)
            (*row)[table.before_columns[n]] = observation.before[n];
    }
    Status PutIndex(TableId id, const TableLayout& table, const IndexLayout& index, const Row& row) {
        IndexImage image; auto status = Image(id, table, index, row, &image); if (!status.ok()) return status;
        return PutIndexImage(index, image);
    }
    Status PutIndexImage(const IndexLayout& index, const IndexImage& image) {
        Status status;
        if (image.unique) {
            std::vector<uint8_t> value; status = transaction->GetForUpdate(*db->family, image.key, &value);
            if (status.ok()) {
                std::string owner; status = Owner(index, {value.data(), value.size()}, &owner);
                if (status.ok() && owner != image.owner) status = Status::InvalidArgument("unique constraint: " + index.definition.name);
            } else if (status.IsNotFound()) status = {};
            if (!status.ok()) return status;
        }
        return transaction->Put(*db->family, image.key, image.value);
    }
    Status RemoveIndexImage(const IndexLayout& index, const IndexImage& image) {
        Status status;
        if (image.unique) {
            std::vector<uint8_t> value; status = transaction->GetForUpdate(*db->family, image.key, &value);
            if (status.IsNotFound()) return index.definition.state == IndexState::kBuilding ? Status::OK() : Status::Corruption("missing unique index entry");
            if (!status.ok()) return status;
            std::string owner; status = Owner(index, {value.data(), value.size()}, &owner); if (!status.ok()) return status;
            if (owner != image.owner) return index.definition.state == IndexState::kBuilding ? Status::OK() : Status::Corruption("unique index owner differs from base row");
        }
        return transaction->Delete(*db->family, image.key);
    }
    Status CheckParents(TableId id, const TableLayout& table, const Row& row, const Row* before) {
        if (table.schema.foreign_keys.empty()) return {};
        for (const auto& reference : catalog->outgoing.at(id)) {
            const auto& key = table.schema.foreign_keys[reference.ordinal];
            const auto fields = Select(row, key.columns);
            if (HasNull(fields) || (before && fields == Select(*before, key.columns))) continue;
            std::shared_ptr<const TableLayout> parent;
            auto status = Table(reference.parent, &parent); if (!status.ok()) return status;
            std::string tuple;
            status = EncodeTuple(parent->schema, key.referenced_columns, fields, true, &tuple);
            if (!status.ok()) return status;
            auto encoded = (reference.parent_index ? IndexPrefix(reference.parent, reference.parent_index, parent->storage_format) : RowPrefix(reference.parent, parent->storage_format)) + tuple;
            if (!reference.parent_index) {
                const auto found = observed.find(encoded);
                if (found != observed.end()) {
                    if (!found->second.exists) return Status::InvalidArgument("foreign-key constraint: " + key.name);
                    if (!found->second.protected_key) {
                        status = transaction->TrackForUpdate(*db->family, encoded);
                        if (!status.ok()) return status;
                        found->second.protected_key = true;
                    }
                    continue;
                }
            }
            std::vector<uint8_t> bytes;
            status = transaction->GetForUpdate(*db->family, encoded, &bytes);
            if (status.IsNotFound()) return Status::InvalidArgument("foreign-key constraint: " + key.name);
            if (!status.ok()) return status;
            if (!reference.parent_index) {
                Row found; status = StoredRow(*parent, fields, {bytes.data(), bytes.size()}, &found);
                if (!status.ok()) return status;
                RememberRead(std::move(encoded), *parent, &found, true);
            } else {
                const auto index = std::find_if(parent->indexes.begin(), parent->indexes.end(), [&](const auto& item) { return item.definition.id == reference.parent_index; });
                std::string owner; status = Owner(*index, {bytes.data(), bytes.size()}, &owner); if (!status.ok()) return status;
            }
        }
        return {};
    }
    Status CheckChildren(TableId id, const TableLayout& parent, const Row& before, const Row* after) {
        if (catalog->incoming.empty()) return {};
        const auto found = catalog->incoming.find(id); if (found == catalog->incoming.end()) return {};
        for (const auto& reference : found->second) {
            std::shared_ptr<const TableLayout> child;
            auto status = Table(reference.child, &child); if (!status.ok()) return status;
            const auto& key = child->schema.foreign_keys[reference.ordinal];
            const auto fields = Select(before, key.referenced_columns);
            if (HasNull(fields) || (after && fields == Select(*after, key.referenced_columns))) continue;
            std::string tuple; status = EncodeTuple(child->schema, key.columns, fields, false, &tuple);
            if (!status.ok()) return status;
            const auto lower = (reference.child_index ? IndexPrefix(reference.child, reference.child_index, child->storage_format) : RowPrefix(reference.child, child->storage_format)) + tuple;
            const auto upper = *encoding::PrefixSuccessor(lower);
            ReadOptions read; read.iterate_lower_bound = lower; read.iterate_upper_bound = upper;
            auto cursor = transaction->NewIterator(read, *db->family); cursor->SeekToFirst();
            status = cursor->status(); if (!status.ok()) return status;
            if (cursor->Valid()) return Status::InvalidArgument("foreign-key RESTRICT: " + key.name);
            // Snapshot absence alone permits write skew. Revalidate the exact
            // child span in the latest view under native commit range ownership.
            // Restoring this exact referenced key in our final writes makes
            // that requirement obsolete; a different parent key never does.
            std::string parent_tuple;
            status = EncodeTuple(parent.schema, key.referenced_columns, fields, true, &parent_tuple);
            if (!status.ok()) return status;
            const auto parent_key = (reference.parent_index ?
                IndexPrefix(id, reference.parent_index, parent.storage_format) :
                RowPrefix(id, parent.storage_format)) + parent_tuple;
            status = transaction->RequireEmptyRangeUnlessPut(*db->family, lower, upper, parent_key);
            if (!status.ok()) return status;
        }
        return {};
    }
};

struct Cursor::Impl {
    std::shared_ptr<Database::Impl> db;
    std::shared_ptr<const TableLayout> table;
    TableId table_id = 0;
    const IndexLayout* index = nullptr;
    std::unique_ptr<axiom::Iterator> iterator, base;
    std::vector<uint32_t> projection;
    Row current, primary;
    bool reverse = false, covering = false, valid = false;
    Status error;
    void Decode() {
        valid = false; current.clear(); primary.clear();
        error = Guard([&]() -> Status {
            if (db->closed.load(std::memory_order_acquire)) return Status::ShutdownInProgress("relational database closed");
            if (!iterator->status().ok()) return iterator->status();
            if (!iterator->Valid()) return {};
            Row full;
            if (!index) {
                auto status = PrimaryFromKey(table_id, *table, iterator->key(), &primary); if (!status.ok()) return status;
                status = StoredRow(*table, primary, iterator->value(), &full); if (!status.ok()) return status;
            } else {
                const auto key = iterator->key(); const auto prefix = IndexPrefix(table_id, index->definition.id, table->storage_format);
                if (key.size() < prefix.size() || key.view().substr(0, prefix.size()) != prefix) return Status::Corruption("index cursor escaped prefix");
                size_t offset = prefix.size(); Row fields, suffix, included;
                auto status = DecodeTuple(table->schema, index->definition.columns, key, &offset, &fields); if (!status.ok()) return status;
                const bool unique = index->definition.unique && !(index->definition.nulls_distinct && HasNull(fields));
                auto payload = iterator->value();
                if (unique) {
                    if (offset != key.size()) return Status::Corruption("trailing unique index key bytes");
                    size_t at = 0; uint64_t length = payload.size();
                    if (!index->compact_owner && (!ReadNumber(payload, &at, 4, &length) || length > payload.size() - at))
                        return Status::Corruption("truncated unique index payload");
                    size_t pk_at = 0; status = DecodeTuple(table->schema, index->suffix, {payload.data() + at, static_cast<size_t>(length)}, &pk_at, &suffix);
                    if (!status.ok() || pk_at != length) return Status::Corruption("invalid unique index primary suffix");
                    at += length; payload = {payload.data() + at, payload.size() - at};
                } else {
                    status = DecodeTuple(table->schema, index->suffix, key, &offset, &suffix);
                    if (!status.ok() || offset != key.size()) return Status::Corruption("invalid index primary suffix");
                }
                full.resize(table->schema.columns.size());
                if (table->storage_format == 2) status = DecodeValue(table->schema, index->value, payload, &full);
                else status = DecodeRow(table->schema, index->definition.include, payload, &included);
                if (!status.ok()) return status;
                for (size_t n = 0; n < fields.size(); ++n) full[index->definition.columns[n]] = std::move(fields[n]);
                for (size_t n = 0; n < suffix.size(); ++n) full[index->suffix[n]] = std::move(suffix[n]);
                for (size_t n = 0; n < included.size(); ++n) full[index->definition.include[n]] = std::move(included[n]);
                primary = Select(full, table->schema.primary_key);
                if (!covering) {
                    std::string row_key; status = RowKey(table_id, *table, primary, &row_key); if (!status.ok()) return status;
                    base->Seek(row_key);
                    if (!base->status().ok()) return base->status();
                    if (!base->Valid() || base->key().compare(row_key) != 0) return Status::Corruption("index refers to missing base row");
                    status = StoredRow(*table, primary, base->value(), &full); if (!status.ok()) return status;
                    IndexImage expected; status = Image(table_id, *table, *index, full, &expected); if (!status.ok()) return status;
                    if (key.compare(expected.key) != 0 || iterator->value().compare(expected.value) != 0) return Status::Corruption("index differs from base row");
                }
            }
            current = Select(full, projection); valid = true; return {};
        });
    }
};

Database::Database(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Database::~Database() { if (impl_) (void)Close(); }
Status Database::Open(const Options& options, const std::string& directory, std::unique_ptr<Database>* output) {
    if (!output) return Status::InvalidArgument("null relational database output");
    if (options.merge_operators.count(kFamily) || options.compaction_filters.count(kFamily) || options.ttl_seconds.count(kFamily))
        return Status::InvalidArgument("relational rows cannot have independent merge/filter/TTL hooks");
    return Guard([&]() -> Status {
        auto state = std::make_shared<Impl>(); state->administration.sync = !options.disable_wal;
        auto status = axiom::DB::Open(options, directory, &state->db); if (!status.ok()) return status;
        status = state->db->GetColumnFamily(kFamily, &state->family);
        if (status.IsNotFound()) status = state->db->CreateColumnFamily(kFamily, {}, &state->family);
        if (!status.ok()) return status;
        std::vector<uint8_t> value; status = state->db->Get({}, *state->family, CatalogKey(), &value);
        if (status.IsNotFound()) {
            auto existing = state->db->NewIterator({}, *state->family); existing->SeekToFirst();
            if (!existing->status().ok()) return existing->status();
            if (existing->Valid()) return Status::Corruption("relational data exists without its catalog");
            existing.reset();
            auto catalog = std::make_shared<Catalog>(); std::lock_guard<std::mutex> writer(state->schema_writer);
            status = state->Publish(catalog, false);
        } else if (status.ok()) {
            status = DecodeCatalog({value.data(), value.size()}, &state->catalog);
            if (status.ok()) state->live.store(state->catalog.get(), std::memory_order_release);
        }
        if (!status.ok()) return status;
        status = state->Reclaim(); if (!status.ok()) return status;
        *output = std::unique_ptr<Database>(new Database(std::move(state))); return {};
    });
}
Status Database::CreateTable(const Schema& definition, TableId* output) {
    if (!output) return Status::InvalidArgument("null table output");
    return Guard([&]() -> Status {
        auto status = ValidateSchema(definition); if (!status.ok()) return status;
        std::lock_guard<std::mutex> writer(impl_->schema_writer); status = impl_->Ready(); if (!status.ok()) return status;
        for (const auto& [id, table] : impl_->catalog->tables) { (void)id; if (table->schema.name == definition.name) return Status::InvalidArgument("table already exists"); }
        auto next = std::make_shared<Catalog>(*impl_->catalog);
        if (next->next_table == UINT64_MAX || definition.indexes.size() >= UINT64_MAX - next->next_index) return Status::NotSupported("relational identifiers exhausted");
        const TableId id = next->next_table++; auto table = std::make_shared<TableLayout>(); table->schema = definition;
        next->format = 3; // Old readers must reject compact keys and values.
        for (auto& index : table->schema.indexes) { index.id = next->next_index++; index.state = IndexState::kReady; }
        std::set<TableId> parents;
        for (auto& key : table->schema.foreign_keys) {
            next->format = std::max<uint64_t>(next->format, 2); // Never downgrade the old-reader barrier.
            if (!key.referenced_table) key.referenced_table = id;
            const auto found = next->tables.find(key.referenced_table);
            if (key.referenced_table != id && found == next->tables.end()) return Status::InvalidArgument("foreign-key parent table missing");
            if (key.referenced_columns.empty()) key.referenced_columns = key.referenced_table == id ?
                table->schema.primary_key : found->second->schema.primary_key;
            if (key.referenced_table != id) parents.insert(key.referenced_table);
        }
        // A pre-DDL parent transaction must not commit without the newly
        // installed inbound checks, even when it never touched the child.
        for (auto parent_id : parents) {
            auto parent = std::make_shared<TableLayout>(*next->tables.at(parent_id));
            if (parent->generation == UINT64_MAX) return Status::NotSupported("relational generation exhausted");
            ++parent->generation; next->tables[parent_id] = std::move(parent);
        }
        table->Compile(); next->tables.emplace(id, table);
        status = impl_->Publish(next, true); if (status.ok()) *output = id; return status;
    });
}
Status Database::FindTable(const std::string& name, TableId* output) const {
    if (!output) return Status::InvalidArgument("null table output");
    const auto reader = impl_->readers.Enter(); auto status = impl_->Ready(); if (!status.ok()) return status;
    for (const auto& [id, table] : impl_->Live().tables) if (table->schema.name == name) { *output = id; return {}; }
    return Status::NotFound("relational table");
}
Status Database::DescribeTable(TableId id, Schema* output) const {
    if (!output) return Status::InvalidArgument("null schema output");
    return Guard([&]() -> Status {
        const auto reader = impl_->readers.Enter(); auto status = impl_->Ready(); if (!status.ok()) return status;
        const auto& catalog = impl_->Live();
        const auto found = catalog.tables.find(id); if (found == catalog.tables.end()) return Status::NotFound("relational table");
        *output = found->second->schema; return {};
    });
}
Status Database::ListTables(std::vector<std::pair<TableId, Schema>>* output) const {
    if (!output) return Status::InvalidArgument("null table list output");
    return Guard([&]() -> Status {
        const auto reader = impl_->readers.Enter(); auto status = impl_->Ready(); if (!status.ok()) return status;
        std::vector<std::pair<TableId, Schema>> result;
        for (const auto& [id, table] : impl_->Live().tables) result.emplace_back(id, table->schema);
        *output = std::move(result); return {};
    });
}
Status Database::DropTable(TableId id) {
    return Guard([&]() -> Status {
        { std::lock_guard<std::mutex> writer(impl_->schema_writer); auto status = impl_->Ready(); if (!status.ok()) return status;
          if (!impl_->catalog->tables.count(id)) return Status::NotFound("relational table");
          auto next = std::make_shared<Catalog>(*impl_->catalog);
          const auto format = next->tables.at(id)->storage_format;
          next->tables.erase(id); next->garbage.push_back({id, 0, format});
          status = impl_->Publish(next, true); if (!status.ok()) return status; }
        return impl_->Reclaim();
    });
}
Status Database::BeginIndex(TableId id, const Index& definition) {
    return Guard([&]() -> Status {
        std::lock_guard<std::mutex> writer(impl_->schema_writer); auto status = impl_->Ready(); if (!status.ok()) return status;
        const auto found = impl_->catalog->tables.find(id); if (found == impl_->catalog->tables.end()) return Status::NotFound("relational table");
        if (definition.id) return Status::InvalidArgument("index ID is assigned by catalog");
        auto table = std::make_shared<TableLayout>(*found->second);
        auto validation = table->schema; for (auto& index : validation.indexes) index.id = 0;
        validation.indexes.push_back(definition); status = ValidateSchema(validation); if (!status.ok()) return status;
        auto next = std::make_shared<Catalog>(*impl_->catalog);
        if (next->next_index == UINT64_MAX || table->generation == UINT64_MAX) return Status::NotSupported("relational generation exhausted");
        auto index = definition; index.id = next->next_index++; index.state = IndexState::kBuilding;
        table->schema.indexes.push_back(index); ++table->generation; table->Compile(); next->tables[id] = table;
        return impl_->Publish(next, true, ProgressKey(id, index.id, table->storage_format));
    });
}
Status Database::DropIndex(TableId id, const std::string& name) {
    return Guard([&]() -> Status {
        { std::lock_guard<std::mutex> writer(impl_->schema_writer); auto status = impl_->Ready(); if (!status.ok()) return status;
          const auto found = impl_->catalog->tables.find(id); if (found == impl_->catalog->tables.end()) return Status::NotFound("relational table");
          auto table = std::make_shared<TableLayout>(*found->second);
          auto item = std::find_if(table->schema.indexes.begin(), table->schema.indexes.end(), [&](const auto& x) { return x.name == name; });
          if (item == table->schema.indexes.end()) return Status::NotFound("relational index");
          if (table->generation == UINT64_MAX) return Status::NotSupported("relational generation exhausted");
          auto next = std::make_shared<Catalog>(*impl_->catalog); next->garbage.push_back({id, item->id, table->storage_format});
          table->schema.indexes.erase(item); ++table->generation; table->Compile(); next->tables[id] = table;
          status = impl_->Publish(next, true); if (!status.ok()) return status; }
        return impl_->Reclaim();
    });
}
Status Database::BeginTransaction(const WriteOptions& writes, const TransactionOptions& options, std::unique_ptr<Transaction>* output) {
    if (!output) return Status::InvalidArgument("null relational transaction output");
    return Guard([&]() -> Status {
        auto state = std::make_unique<Transaction::Impl>(); state->db = impl_;
        { const auto reader = impl_->readers.Enter(); auto status = impl_->Ready(); if (!status.ok()) return status;
          state->catalog = impl_->Live().shared_from_this(); }
        auto status = impl_->db->BeginTransaction(writes, options, &state->transaction); if (!status.ok()) return status;
        *output = std::unique_ptr<Transaction>(new Transaction(std::move(state))); return {};
    });
}
Status Database::CreateIndex(TableId id, const Index& definition) { auto status = BeginIndex(id, definition); return status.ok() ? ResumeIndex(id, definition.name) : status; }
namespace {
// Boundaries split [first, last] evenly over the 8 key bytes after their common
// prefix. Ranges only partition the work: together they always cover every row
// key, so boundary quality changes balance, never which rows are indexed.
std::vector<std::string> SplitKeys(const std::string& first, const std::string& last, uint32_t ranges) {
    size_t common = 0; while (common < first.size() && common < last.size() && first[common] == last[common]) ++common;
    auto word = [&](const std::string& key) {
        uint64_t value = 0;
        for (size_t n = 0; n < 8; ++n) value = value << 8 | (common + n < key.size() ? static_cast<uint8_t>(key[common + n]) : 0);
        return value;
    };
    const uint64_t low = word(first), high = word(last); std::vector<std::string> bounds;
    if (high <= low) return bounds;
    for (uint32_t n = 1; n < ranges; ++n) {
        const uint64_t value = low + static_cast<uint64_t>((static_cast<unsigned __int128>(high - low) * n) / ranges);
        std::string bound = first.substr(0, common);
        for (int shift = 56; shift >= 0; shift -= 8) bound.push_back(static_cast<char>(value >> shift));
        if (bound > first && (bounds.empty() || bound > bounds.back())) bounds.push_back(std::move(bound));
    }
    return bounds;
}
} // namespace

Status Database::ResumeIndex(TableId id, const std::string& name, const std::function<void(uint64_t)>& progress, size_t builders,
                             IndexBuildStats* stats) {
    return Guard([&]() -> Status {
        uint64_t envelope = 0;
        if (!impl_->db->GetIntProperty("axiom.wal-max-bytes", &envelope) || envelope == 0)
            return Status::NotSupported("engine WAL envelope unavailable for index backfill");
        if (builders == 0) builders = std::max(1u, std::thread::hardware_concurrency());
        // Every batch re-reads the catalog: the index may have been dropped or published meanwhile.
        auto building = [&](Transaction& transaction, std::shared_ptr<const TableLayout>* table, const IndexLayout** found) -> Status {
            auto status = transaction.impl_->Table(id, table); if (!status.ok()) return status;
            const auto item = std::find_if((*table)->indexes.begin(), (*table)->indexes.end(), [&](const auto& x) { return x.definition.name == name; });
            if (item == (*table)->indexes.end()) return Status::NotFound("relational index");
            *found = &*item; return {};
        };
        // 1. The range plan: written once, from the first and last row key in one
        // snapshot, then reused by every resume. A cursor left by the earlier
        // single-builder format becomes the plan's exclusive start.
        std::string prefix, limit, progress_key; std::vector<std::string> bounds;
        for (;;) {
            std::unique_ptr<Transaction> transaction; auto status = BeginTransaction(impl_->administration, {}, &transaction); if (!status.ok()) return status;
            std::shared_ptr<const TableLayout> table; const IndexLayout* found = nullptr;
            status = building(*transaction, &table, &found); if (!status.ok()) return status;
            if (found->definition.state == IndexState::kReady) return {};
            progress_key = ProgressKey(id, found->definition.id, table->storage_format);
            prefix = RowPrefix(id, table->storage_format); limit = *encoding::PrefixSuccessor(prefix);
            auto& native = *transaction->impl_->transaction; std::vector<uint8_t> value;
            status = native.GetForUpdate(*impl_->family, progress_key, &value);
            if (!status.ok()) return status.IsNotFound() ? Status::Corruption("building index has no progress record") : status;
            std::string start = prefix;
            if (!value.empty()) {
                const Slice cursor(value.data(), value.size());
                if (cursor.size() < prefix.size() || cursor.view().substr(0, prefix.size()) != prefix) return Status::Corruption("invalid index build cursor");
                size_t at = prefix.size(); Row primary;
                status = DecodeTuple(table->schema, table->schema.primary_key, cursor, &at, &primary);
                if (!status.ok() || at != cursor.size()) return Status::Corruption("malformed index build cursor tuple");
                start = cursor.ToString() + '\0';
            }
            status = native.GetForUpdate(*impl_->family, BackfillPlanKey(progress_key), &value);
            if (status.ok()) {
                if (!ParsePlan(value, &bounds)) return Status::Corruption("malformed index build plan");
                (void)transaction->Rollback(); break;
            }
            if (!status.IsNotFound()) return status;
            ReadOptions options; options.iterate_lower_bound = start; options.iterate_upper_bound = limit;
            auto iterator = native.NewIterator(options, *impl_->family);
            iterator->SeekToFirst(); std::string first = iterator->Valid() ? iterator->key().ToString() : std::string();
            if (iterator->Valid()) iterator->SeekToLast();
            if (!iterator->status().ok()) return iterator->status();
            bounds.clear(); bounds.push_back(start);
            if (!first.empty()) {
                // Several ranges per builder, so builders that finish early take the remainder of a skewed table.
                auto split = SplitKeys(first, iterator->key().ToString(), static_cast<uint32_t>(std::min<size_t>(builders * 16, 1u << 20)));
                bounds.insert(bounds.end(), split.begin(), split.end());
            }
            iterator.reset(); std::string plan; AppendLength(&plan, bounds.size());
            for (const auto& bound : bounds) { AppendLength(&plan, bound.size()); plan += bound; }
            status = native.Put(*impl_->family, BackfillPlanKey(progress_key), plan); if (!status.ok()) return status;
            status = transaction->Commit();
            if (status.IsBusy() || status.code() == Status::Code::kAborted) { bounds.clear(); continue; }
            if (!status.ok()) return status;
            break;
        }
        // 2. Builders take ranges in order. Within a range, rows are copied in key
        // order until the encoded index writes fill the engine's WAL flush envelope
        // (at least one row). Each row comes from the batch snapshot and is tracked
        // for update exactly as GetForUpdate would, so a racing row commit
        // conflicts the batch, which restarts from the range's durable cursor.
        // A non-unique entry belongs to exactly one of those tracked rows, so it
        // is published without its own lock or validation (PutUntracked); a
        // unique entry keeps GetForUpdate's duplicate check. Batches do not wait
        // for the WAL: the WAL is durable as a prefix, so READY's synchronous
        // catalog commit below makes every batch durable. A crash before then
        // loses only a suffix of each range, whose cursor moved with it.
        WriteOptions backfill = impl_->administration; backfill.sync = false;
        const uint32_t ranges = static_cast<uint32_t>(bounds.size());
        std::atomic<uint32_t> next{0}; std::atomic<bool> stop{false}; std::atomic<uint64_t> batches{0}, retries{0};
        std::mutex failure_mutex; Status failure; std::mutex progress_mutex; uint64_t completed = 0; // completed: progress_mutex
        auto fail = [&](Status status) { std::lock_guard<std::mutex> lock(failure_mutex); if (failure.ok()) failure = std::move(status); stop.store(true); };
        auto copy_range = [&](uint32_t range) -> Status {
            const auto range_key = BackfillRangeKey(progress_key, range);
            const std::string& upper = range + 1 < ranges ? bounds[range + 1] : limit;
            // Each batch's source row keys and non-unique entries, back to back;
            // these buffers keep their capacity across the range's batches.
            struct Entry { size_t at, key_size, value_size; };
            std::string tracked, entries, last; std::vector<std::pair<size_t, size_t>> spans; std::vector<Entry> entry_spans;
            std::vector<Slice> keys, values; Row primary, row; IndexImage image;
            while (!stop.load(std::memory_order_relaxed)) {
                std::unique_ptr<Transaction> transaction; auto status = BeginTransaction(backfill, {}, &transaction); if (!status.ok()) return status;
                std::shared_ptr<const TableLayout> table; const IndexLayout* found = nullptr;
                status = building(*transaction, &table, &found); if (!status.ok()) return status;
                if (found->definition.state == IndexState::kReady) return {};
                auto& native = *transaction->impl_->transaction; std::vector<uint8_t> value;
                status = native.GetForUpdate(*impl_->family, range_key, &value);
                if (status.ok() && value.size() == 1 && value[0] == 'D') return {};
                if (!status.ok() && !status.IsNotFound()) return status;
                std::string lower = bounds[range];
                if (status.ok()) {
                    if (value.empty() || value[0] != 'C') return Status::Corruption("malformed index build range cursor");
                    lower.assign(reinterpret_cast<const char*>(value.data()) + 1, value.size() - 1); lower.push_back('\0');
                }
                ReadOptions options; options.iterate_lower_bound = lower; options.iterate_upper_bound = upper;
                auto iterator = native.NewIterator(options, *impl_->family); iterator->SeekToFirst();
                uint64_t bytes = 0, rows = 0; tracked.clear(); entries.clear(); spans.clear(); entry_spans.clear();
                while (iterator->Valid() && (rows == 0 || bytes + range_key.size() + spans.back().second + 1 < envelope)) {
                    const auto key = iterator->key();
                    spans.emplace_back(tracked.size(), key.size()); tracked.append(key.data(), key.size());
                    status = PrimaryFromKey(id, *table, key, &primary); if (!status.ok()) return status;
                    status = StoredRow(*table, primary, iterator->value(), &row); if (!status.ok()) return status;
                    status = Image(id, *table, *found, row, &image); if (!status.ok()) return status;
                    if (image.unique) { status = transaction->impl_->PutIndexImage(*found, image); if (!status.ok()) return status; }
                    else { entry_spans.push_back({entries.size(), image.key.size(), image.value.size()}); entries += image.key; entries += image.value; }
                    bytes += image.key.size() + image.value.size(); ++rows;
                    iterator->Next();
                }
                if (!iterator->status().ok()) return iterator->status();
                const bool done = !iterator->Valid(); iterator.reset();
                if (rows) last.assign(tracked, spans.back().first, spans.back().second); else last.clear();
                keys.clear();
                for (const auto& [at, size] : spans) keys.emplace_back(std::string_view(tracked).substr(at, size));
                status = native.TrackForUpdate(*impl_->family, keys.data(), keys.size()); if (!status.ok()) return status;
                if (!entry_spans.empty()) {
                    keys.clear(); values.clear();
                    for (const auto& entry : entry_spans) {
                        keys.emplace_back(std::string_view(entries).substr(entry.at, entry.key_size));
                        values.emplace_back(std::string_view(entries).substr(entry.at + entry.key_size, entry.value_size));
                    }
                    status = native.PutUntracked(*impl_->family, keys.data(), values.data(), keys.size()); if (!status.ok()) return status;
                }
                status = native.Put(*impl_->family, range_key, done ? std::string("D") : 'C' + last); if (!status.ok()) return status;
                status = transaction->Commit();
                if (status.IsBusy() || status.code() == Status::Code::kAborted) { retries.fetch_add(1, std::memory_order_relaxed); continue; }
                if (!status.ok()) return status;
                batches.fetch_add(1, std::memory_order_relaxed);
                if (rows && progress) {
                    std::lock_guard<std::mutex> lock(progress_mutex); completed += rows;
                    try { progress(completed); } catch (const std::exception& e) { return Status::Aborted(std::string("index progress callback: ") + e.what()); }
                }
                if (done) return {};
            }
            return {};
        };
        std::vector<std::thread> threads;
        for (size_t n = 0; n < std::min<size_t>(builders, ranges); ++n) threads.emplace_back([&] {
            try {
                for (uint32_t range; !stop.load() && (range = next.fetch_add(1)) < ranges;) {
                    auto status = copy_range(range); if (!status.ok()) { fail(std::move(status)); return; }
                }
            } catch (const std::exception& e) { fail(Status::Aborted(std::string("index backfill: ") + e.what())); }
        });
        for (auto& thread : threads) thread.join();
        if (stats) *stats = {batches.load(), retries.load(), 0, 0};
        if (!failure.ok()) return failure;
        // 3. Publish READY once every range is done, at an unchanged table generation.
        // Its synchronous commit is also every batch's durability point. Only other
        // schema changes serialize with it; no transaction waits for it.
        for (;;) {
            std::unique_ptr<Transaction> transaction; auto status = BeginTransaction(impl_->administration, {}, &transaction); if (!status.ok()) return status;
            std::shared_ptr<const TableLayout> table; const IndexLayout* found = nullptr;
            status = building(*transaction, &table, &found); if (!status.ok()) return status;
            if (found->definition.state == IndexState::kReady) return {};
            auto& native = *transaction->impl_->transaction;
            for (uint32_t range = 0; range < ranges; ++range) {
                std::vector<uint8_t> value; status = native.Get(*impl_->family, BackfillRangeKey(progress_key, range), &value);
                if (!status.ok() || value.size() != 1 || value[0] != 'D') return status.ok() || status.IsNotFound() ? Status::Corruption("index build range incomplete") : status;
            }
            (void)transaction->Rollback();
            const auto waited = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> writer(impl_->schema_writer); status = impl_->Ready(); if (!status.ok()) return status;
            const auto owned = std::chrono::steady_clock::now();
            if (stats) stats->ready_lock_seconds += std::chrono::duration<double>(owned - waited).count();
            const auto current = impl_->catalog->tables.find(id);
            if (current == impl_->catalog->tables.end()) return Status::NotFound("relational table");
            if (current->second->generation != table->generation) continue;
            auto ready = std::make_shared<TableLayout>(*table);
            for (auto& index : ready->schema.indexes) if (index.id == found->definition.id) index.state = IndexState::kReady;
            // Writes maintain a BUILDING index exactly as a READY one, so READY keeps the
            // table generation: in-flight transactions stay valid and nothing waits.
            ready->Compile(); auto next_catalog = std::make_shared<Catalog>(*impl_->catalog); next_catalog->tables[id] = ready;
            status = impl_->Publish(next_catalog, false);
            if (stats) stats->ready_commit_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - owned).count();
            return status;
        }
    });
}
Status Database::Flush() { return impl_->db->Flush(); }
Status Database::Close() { impl_->closed.store(true, std::memory_order_release); return impl_->db->Close(); }
bool Database::GetIntProperty(Slice name, uint64_t* value) const { return impl_->db->GetIntProperty(name, value); }
bool Database::GetProperty(Slice name, std::string* value) const { return impl_->db->GetProperty(name, value); }
void Database::SetCommitTestHook(std::function<void()> hook) { impl_->commit_test_hook = std::move(hook); }

Transaction::Transaction(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Transaction::~Transaction() = default;
Status Transaction::Write(TableId id, const Row* key, const Row* row, unsigned mode) {
    auto status = Guard([&]() -> Status {
        std::shared_ptr<const TableLayout> table; auto result = impl_->Table(id, &table); if (!result.ok()) return result;
        if (row) { result = ValidateRow(table->schema, *row); if (!result.ok()) return result; }
        const auto primary = key ? *key : Select(*row, table->schema.primary_key);
        std::string encoded; result = RowKey(id, *table, primary, &encoded); if (!result.ok()) return result;
        if (row) for (size_t n = 0; n < primary.size(); ++n)
            if (primary[n] != (*row)[table->schema.primary_key[n]])
                return Status::InvalidArgument("primary-key change requires transactional Delete and Insert");
        auto observed = impl_->observed.find(encoded);
        bool exists = false, staged = false;
        Row before;
        if (observed != impl_->observed.end()) {
            exists = observed->second.exists;
            if (!observed->second.protected_key && ((!exists && mode == 3) || !impl_->savepoints.empty())) {
                // A no-op delete has no write to validate; a savepoint can
                // discard a future write. Both retain GetForUpdate's dependency
                // even when an ordinary Get supplied the row/absence proof.
                result = impl_->transaction->TrackForUpdate(*impl_->db->family, encoded);
                if (!result.ok()) return result;
                observed->second.protected_key = true;
            }
            if (exists) impl_->Before(id, *table, primary, observed->second, &before);
        } else if (mode == 0) {
            std::string value; result = table->storage_format == 2 ? EncodeValue(table->schema, table->value, *row, &value) :
                EncodeRow(table->schema, table->all, *row, &value); if (!result.ok()) return result;
            result = impl_->transaction->Insert(*impl_->db->family, encoded, value);
            if (!result.ok()) return result;
            staged = true;
        } else {
            std::vector<uint8_t> old;
            result = impl_->transaction->GetForUpdate(*impl_->db->family, encoded, &old);
            exists = result.ok(); if (!exists && !result.IsNotFound()) return result;
            if (exists) {
                result = StoredRow(*table, primary, {old.data(), old.size()}, &before); if (!result.ok()) return result;
            }
        }
        if (mode == 0 && exists) return Status::InvalidArgument("primary-key constraint");
        if (mode == 1 && !exists) return Status::NotFound("relational row");
        if (mode == 3 && !exists) return {};
        for (const auto& index : table->indexes) {
            IndexImage previous, next;
            if (exists) { result = Image(id, *table, index, before, &previous); if (!result.ok()) return result; }
            if (row) { result = Image(id, *table, index, *row, &next); if (!result.ok()) return result; }
            // Changes to unindexed columns require no index lookup, tombstone,
            // WAL record or rewrite. Included columns still participate.
            if (exists && row && previous.key == next.key && previous.value == next.value) continue;
            if (exists) { result = impl_->RemoveIndexImage(index, previous); if (!result.ok()) return result; }
            if (row) { result = impl_->PutIndexImage(index, next); if (!result.ok()) return result; }
        }
        if (row && !staged) {
            std::string value; result = table->storage_format == 2 ? EncodeValue(table->schema, table->value, *row, &value) :
                EncodeRow(table->schema, table->all, *row, &value); if (!result.ok()) return result;
            result = impl_->transaction->Put(*impl_->db->family, encoded, value);
        } else if (!row) result = impl_->transaction->Delete(*impl_->db->family, encoded);
        // Keep prior reads coherent with our writes without admitting write-only
        // rows. Do this before FK checks, which may read this row as a parent
        // (including a self-reference) and may grow the observation map.
        if (result.ok() && observed != impl_->observed.end())
            impl_->Refresh(observed->second, *table, row, true);
        if (result.ok() && exists) result = impl_->CheckChildren(id, *table, before, row);
        if (result.ok() && row) result = impl_->CheckParents(id, *table, *row, exists ? &before : nullptr);
        return result;
    });
    if (!status.ok() && impl_->failure.ok()) impl_->failure = status;
    return status;
}
Status Transaction::Insert(TableId table, const Row& row) { return Write(table, nullptr, &row, 0); }
Status Transaction::Update(TableId table, const Row& key, const Row& row) { return Write(table, &key, &row, 1); }
Status Transaction::Upsert(TableId table, const Row& row) { return Write(table, nullptr, &row, 2); }
Status Transaction::Delete(TableId table, const Row& key) { return Write(table, &key, nullptr, 3); }
Status Transaction::Read(TableId id, const Row& key, Row* row, bool for_update) {
    if (!row) return Status::InvalidArgument("null relational row output");
    return Guard([&]() -> Status {
        std::shared_ptr<const TableLayout> table; auto status = impl_->Table(id, &table); if (!status.ok()) return status;
        std::string encoded; status = RowKey(id, *table, key, &encoded); if (!status.ok()) return status;
        std::vector<uint8_t> bytes;
        status = for_update ? impl_->transaction->GetForUpdate(*impl_->db->family, encoded, &bytes) : impl_->transaction->Get(*impl_->db->family, encoded, &bytes);
        if (status.IsNotFound()) impl_->RememberRead(std::move(encoded), *table, nullptr, for_update);
        if (!status.ok()) return status;
        status = StoredRow(*table, key, {bytes.data(), bytes.size()}, row);
        if (status.ok()) impl_->RememberRead(std::move(encoded), *table, row, for_update);
        return status;
    });
}
Status Transaction::Get(TableId table, const Row& key, Row* row) { return Read(table, key, row, false); }
Status Transaction::GetForUpdate(TableId table, const Row& key, Row* row) { return Read(table, key, row, true); }
Status Transaction::MultiGet(TableId id, const Row* keys, size_t count, Row* rows, Status* statuses) {
    return ReadMany(&id, true, keys, count, rows, statuses, false);
}
Status Transaction::MultiGetForUpdate(TableId id, const Row* keys, size_t count, Row* rows, Status* statuses) {
    return ReadMany(&id, true, keys, count, rows, statuses, true);
}
Status Transaction::MultiGet(const TableId* tables, const Row* keys, size_t count, Row* rows, Status* statuses) {
    return ReadMany(tables, false, keys, count, rows, statuses, false);
}
Status Transaction::MultiGetForUpdate(const TableId* tables, const Row* keys, size_t count, Row* rows, Status* statuses) {
    return ReadMany(tables, false, keys, count, rows, statuses, true);
}
Status Transaction::ReadMany(const TableId* ids, bool same_table, const Row* keys, size_t count,
                             Row* rows, Status* statuses, bool for_update) {
    if (!count) return impl_->Ready();
    if (!ids || !keys || !rows || !statuses) return Status::InvalidArgument("invalid relational MultiGet outputs");
    return Guard([&]() -> Status {
        std::vector<std::shared_ptr<const TableLayout>> tables(same_table ? 1 : count);
        auto status = impl_->Table(ids[0], &tables[0]); if (!status.ok()) return status;
        std::vector<std::string> encoded(count); std::vector<Slice> slices; slices.reserve(count);
        std::vector<std::vector<uint8_t>> values(count); std::vector<const ColumnFamilyHandle*> families(count, impl_->db->family.get());
        for (size_t n = 0; n < count; ++n) {
            const size_t t = same_table ? 0 : n;
            if (t) { status = impl_->Table(ids[t], &tables[t]); if (!status.ok()) return status; }
            const auto id = ids[t]; const auto& table = tables[t];
            status = RowKey(id, *table, keys[n], &encoded[n]); if (!status.ok()) return status;
            slices.emplace_back(encoded[n]);
        }
        status = for_update ?
            impl_->transaction->MultiGetForUpdate(families.data(), slices.data(), count, values.data(), statuses) :
            impl_->transaction->MultiGet(families.data(), slices.data(), count, values.data(), statuses);
        if (!status.ok()) return status;
        impl_->observed.reserve(impl_->observed.size() + count);
        for (size_t n = 0; n < count; ++n) {
            const size_t t = same_table ? 0 : n;
            const auto& table = tables[t];
            rows[n].clear();
            if (statuses[n].IsNotFound()) impl_->RememberRead(std::move(encoded[n]), *table, nullptr, for_update);
            if (!statuses[n].ok()) continue;
            statuses[n] = StoredRow(*table, keys[n], {values[n].data(), values[n].size()}, &rows[n]);
            if (statuses[n].ok()) impl_->RememberRead(std::move(encoded[n]), *table, &rows[n], for_update);
        }
        return {};
    });
}
Status Transaction::MakeCursor(TableId id, const std::string* name, const ScanOptions& options, std::unique_ptr<Cursor>* output) {
    if (!output) return Status::InvalidArgument("null relational cursor output");
    return Guard([&]() -> Status {
        std::shared_ptr<const TableLayout> table; auto status = impl_->Table(id, &table); if (!status.ok()) return status;
        auto cursor = std::make_unique<Cursor::Impl>(); cursor->db = impl_->db; cursor->table = table; cursor->table_id = id;
        cursor->reverse = options.reverse; cursor->projection = options.projection.empty() ? table->all : options.projection;
        for (auto column : cursor->projection) if (column >= table->schema.columns.size()) return Status::InvalidArgument("invalid relational projection");
        const std::vector<uint32_t>* key_columns = &table->schema.primary_key;
        std::string prefix = RowPrefix(id, table->storage_format);
        if (name) {
            const auto index = std::find_if(table->indexes.begin(), table->indexes.end(), [&](const auto& item) { return item.definition.name == *name; });
            if (index == table->indexes.end()) return Status::NotFound("relational index");
            if (index->definition.state != IndexState::kReady) return Status::Incomplete("relational index is building");
            cursor->index = &*index; key_columns = &index->definition.columns;
            prefix = IndexPrefix(id, index->definition.id, table->storage_format); cursor->covering = true;
            for (auto column : cursor->projection)
                if (std::find(index->covered.begin(), index->covered.end(), column) == index->covered.end()) cursor->covering = false;
        }
        std::string lower, upper;
        status = Bound(*table, *key_columns, prefix, options.lower, !options.lower_inclusive, false, &lower);
        if (status.ok()) status = Bound(*table, *key_columns, prefix, options.upper, options.upper_inclusive, true, &upper);
        if (!status.ok()) return status;
        if (Slice(lower).compare(upper) > 0) return Status::InvalidArgument("reversed relational scan bounds");
        ReadOptions read; read.iterate_lower_bound = lower; read.iterate_upper_bound = upper;
        cursor->iterator = impl_->transaction->NewIterator(read, *impl_->db->family);
        if (name && !cursor->covering) {
            const auto base_lower = RowPrefix(id, table->storage_format), base_upper = *encoding::PrefixSuccessor(base_lower);
            ReadOptions base; base.iterate_lower_bound = base_lower; base.iterate_upper_bound = base_upper;
            cursor->base = impl_->transaction->NewIterator(base, *impl_->db->family);
        }
        if (options.reverse) cursor->iterator->SeekToLast(); else cursor->iterator->SeekToFirst();
        cursor->Decode(); status = cursor->error; if (!status.ok()) return status;
        *output = std::unique_ptr<Cursor>(new Cursor(std::move(cursor))); return {};
    });
}
Status Transaction::Scan(TableId table, const ScanOptions& options, std::unique_ptr<Cursor>* cursor) { return MakeCursor(table, nullptr, options, cursor); }
Status Transaction::ScanIndex(TableId table, const std::string& index, const ScanOptions& options, std::unique_ptr<Cursor>* cursor) { return MakeCursor(table, &index, options, cursor); }
Status Transaction::SetSavePoint() {
    return Guard([&]() -> Status {
        auto status = impl_->Ready(); if (!status.ok()) return status;
        impl_->savepoints.push_back(impl_->failure); status = impl_->transaction->SetSavePoint();
        if (!status.ok()) impl_->savepoints.pop_back();
        return status;
    });
}
Status Transaction::RollbackToSavePoint() {
    if (impl_->done) return Status::Aborted("relational transaction has ended");
    if (impl_->savepoints.empty()) return Status::NotFound("no relational savepoint");
    const auto status = impl_->transaction->RollbackToSavePoint();
    if (status.ok()) {
        impl_->failure = std::move(impl_->savepoints.back()); impl_->savepoints.pop_back();
        // The native private-write view moved backwards. Forget observations
        // instead of retaining/copying an unbounded history of old row images.
        impl_->observed.clear();
    }
    return status;
}
Status Transaction::Commit() {
    const auto status = Guard([&]() -> Status {
        auto ready = impl_->Ready(); if (!ready.ok()) return ready;
        // In flight from validation through publication: a schema change that
        // altered a touched table either is seen here or waits for this commit.
        const auto reader = impl_->db->readers.Enter(); ready = impl_->db->Ready(); if (!ready.ok()) return ready;
        const auto& catalog = impl_->db->Live();
        for (const auto& [id, generation] : impl_->touched) {
            const auto found = catalog.tables.find(id);
            if (found == catalog.tables.end() || found->second->generation != generation)
                return Status::Aborted("relational schema changed; retry transaction");
        }
        if (impl_->db->commit_test_hook) impl_->db->commit_test_hook();
        return impl_->transaction->Commit();
    });
    if (status.ok()) { impl_->done = true; impl_->observed.clear(); }
    else if (impl_->failure.ok()) impl_->failure = status;
    return status;
}
Status Transaction::Rollback() { impl_->done = true; impl_->observed.clear(); return impl_->transaction->Rollback(); }

Cursor::Cursor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Cursor::~Cursor() = default;
bool Cursor::Valid() const { return impl_->valid && impl_->error.ok() && !impl_->db->closed.load(std::memory_order_acquire); }
const Row& Cursor::row() const { return impl_->current; }
const Row& Cursor::primary_key() const { return impl_->primary; }
bool Cursor::index_only() const { return impl_->covering; }
Status Cursor::status() const { return impl_->db->closed.load(std::memory_order_acquire) ? Status::ShutdownInProgress("relational database closed") : impl_->error; }
void Cursor::Next() {
    if (!Valid()) return;
    if (impl_->reverse) impl_->iterator->Prev(); else impl_->iterator->Next();
    impl_->Decode();
}
} // namespace axiom::relational
