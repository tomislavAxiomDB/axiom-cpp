#pragma once
#include "order_model.h"
#include "../workloads/semantic_engine.h"
#include "../workloads/concurrent_read_phase.h"
#include "../workloads/relational_operations.h"
#include "../../src/relational_codec.h"
#include "order_fk_load.h"
#include "order_fk_schema.h"
#include <libpq-fe.h>
#include <optional>
#include <future>
#include <atomic>

namespace relational_comparison {
// One secondary index built online on an existing order_lines table.
struct IndexBuild { std::string name; std::vector<std::string> columns; };
struct IndexProbe { uint64_t entries = 0, initial = 0; };
class Session {
public:
    virtual ~Session() = default;
    virtual axiom::Status Execute(const Request&, Outcome*, bool commit = true) = 0;
    virtual r::Row Get(Table, const r::Row&) = 0;
    virtual std::vector<r::Row> All(Table) = 0; // bounded fixture validation only
    // Through the named ready index only: order lines whose first indexed
    // column equals value, and how many of those belong to orders <= max_order.
    virtual IndexProbe ProbeIndex(const IndexBuild&, uint64_t, uint64_t) { throw std::runtime_error("index probe unsupported"); }
};
class Engine {
public:
    virtual ~Engine() = default;
    virtual std::unique_ptr<Session> Connect() = 0;
    virtual void Load(size_t callers) = 0;
    virtual void Flush() = 0;
    virtual Json Resources() = 0;
    virtual void Close() = 0;
    // Native online creation while writes may continue; returns once queryable.
    virtual void BuildIndex(const IndexBuild&, const std::function<void(uint64_t)>&) { throw std::runtime_error("online index build unsupported"); }
    virtual std::string IndexBuildMethod() const { return "unsupported"; }
    virtual void DropIndex(const IndexBuild&) { throw std::runtime_error("index drop unsupported"); }
    // Every entry of the named index, and every order_lines row by primary key.
    virtual std::pair<uint64_t, uint64_t> CountIndexAndTable(const IndexBuild&) { throw std::runtime_error("index count unsupported"); }
};
inline std::string IndexColumns(const IndexBuild& spec) {
    std::string out;
    for (const auto& column : spec.columns) out += (out.empty() ? "" : ",") + column;
    return out;
}
// The one order_lines index a plan builds online. Reopened catalogs may carry
// exactly this index in addition to the fixed workload indexes.
inline std::optional<IndexBuild>& PlannedIndex() { static std::optional<IndexBuild> planned; return planned; }
inline bool IndexRowsMatch(const std::set<std::string>& actual, std::set<std::string> expected) {
    if (actual == expected) return true;
    if (!PlannedIndex()) return false;
    expected.insert(PlannedIndex()->name + ":order_lines:" + IndexColumns(*PlannedIndex()));
    return actual == expected;
}
// Fixture oracle using the original, unchanged business-operation definitions.
// Representative runs reuse the retained baseline instead of rerunning it.
class LegacyEngine final : public Engine {
public:
    LegacyEngine(const std::string& path, const SemanticEngine::Settings& settings, const Shape& shape)
        : shape_(shape), db_(path,settings,true) { Require(shape.records<=100003,"legacy adapter is fixture-only"); }
    class Connection final : public Session {
    public:
        explicit Connection(LegacyEngine& engine):engine_(engine){}
        axiom::Status Execute(const Request& request,Outcome* out,bool commit) override {
            auto tx=engine_.db_.BeginTransaction(); relational_workload::Operations operations(*tx,engine_.shape_);
            axiom::Status status;
            switch(request.kind) {
                case Kind::NewOrder: status=operations.NewOrderTxn(request.warehouse,request.district,request.customer,&out->order);break;
                case Kind::Payment: status=operations.PaymentTxn(request.warehouse,request.district,request.customer,request.amount,request.identity);break;
                case Kind::OrderStatus: status=operations.OrderStatusTxn(request.warehouse,request.district,request.customer,&out->order,&out->amount);break;
                case Kind::Delivery: status=operations.DeliveryTxn(request.warehouse,request.district,request.identity,&out->order,&out->amount);break;
                case Kind::StockLevel: status=operations.StockLevelTxn(request.warehouse,request.district,engine_.threshold,&out->amount);break;
            }
            if(status.ok() && commit)status=tx->Commit();
            if(!status.ok() || !commit)Check(tx->Rollback());
            return status;
        }
        r::Row Get(Table table,const r::Row& key) override {
            axiom::encoding::Tuple tuple;for(const auto& value:key)tuple.Unsigned(U(value));
            std::vector<uint8_t> bytes;Check(engine_.db_.Get(axiom::encoding::TableRow(table,tuple),&bytes));
            return Decode(table,key,{bytes.data(),bytes.size()});
        }
        std::vector<r::Row> All(Table table) override {
            const auto prefix=axiom::encoding::TablePrefix(table),limit=*axiom::encoding::PrefixSuccessor(prefix);
            axiom::ReadOptions options;options.iterate_lower_bound=prefix;options.iterate_upper_bound=limit;
            auto cursor=engine_.db_.NewIterator(options);cursor->SeekToFirst();std::vector<r::Row> rows;
            while(cursor->Valid()) {
                r::Row key;for(const auto n:relational_workload::DecodePrimary(cursor->key(),prefix.size()))key.emplace_back(n);
                rows.push_back(Decode(table,std::move(key),cursor->value()));cursor->Next();
            }
            Check(cursor->status());return rows;
        }
    private:
        r::Row Decode(Table table,r::Row key,axiom::Slice bytes) {
            if(table==NewOrder){Require(bytes.empty(),"nonempty legacy queue payload");return key;}
            const auto values=relational_workload::Decode(bytes);Require(values.size()==value_fields[table],"legacy row shape");
            for(const auto value:values)key.emplace_back(value);
            if(table==Customer)key[3]=Signed(U(key[3]));
            key.emplace_back(std::string(engine_.shape_.value_bytes-1-values.size()*8,'\0'));return key;
        }
        LegacyEngine& engine_;
    };
    std::unique_ptr<Session> Connect() override{return std::make_unique<Connection>(*this);}
    void Load(size_t callers) override {
        const auto load=ConcurrentLoadPhase("load",callers,shape_.records,[&](size_t){return [&](uint64_t ordinal,Latency& latency){
            const auto [key,value]=shape_.Initial(ordinal);const auto begin=Ns();Check(db_.Put(key,value));latency.Add(Ns()-begin);return uint64_t{1};};});
        Require(load.keys==shape_.records,"legacy load count");
    }
    void Flush() override{db_.Flush();}
    Json Resources() override{return db_.Resources();}
    void Close() override{db_.Close();}
    uint64_t threshold=20;
private:
    Shape shape_;
    SemanticEngine db_;
};
class AxiomEngine final : public Engine {
public:
    AxiomEngine(const std::string& path, const SemanticEngine::Settings& settings, const Shape& shape,
                uint64_t threshold, uint64_t load_bytes, bool fresh, bool foreign_keys = false, bool extra_indexes = false)
        : shape_(shape), threshold_(threshold), load_bytes_(load_bytes), foreign_keys_(foreign_keys),
          expanded_indexes_(foreign_keys || extra_indexes),
          mount_(std::make_unique<axiom::storage::Mount>(settings.storage_root, settings.storage)) {
        Check(r::Database::Open(settings.options, path, &db_));
        auto schemas = Schemas(foreign_keys_, expanded_indexes_);
        for (size_t t = 1; t < tables_.size(); ++t) {
            for (auto& fk : schemas[t].foreign_keys) {
                Require(tables_[fk.referenced_table] != 0, "FK parent must be created first");
                fk.referenced_table = tables_[fk.referenced_table];
            }
            if (fresh) Check(db_->CreateTable(schemas[t], &tables_[t]));
            else Check(db_->FindTable(names[t], &tables_[t]));
            r::Schema actual; Check(db_->DescribeTable(tables_[t], &actual));
            const auto& expected = schemas[t];
            const bool planned = t == OrderLine && PlannedIndex() && actual.indexes.size() == expected.indexes.size() + 1;
            if (planned) {
                const auto& added = actual.indexes.back(); std::vector<std::string> columns;
                for (const auto column : added.columns) columns.push_back(actual.columns.at(column).name);
                Require(added.name == PlannedIndex()->name && columns == PlannedIndex()->columns && added.include.empty() &&
                    !added.unique && added.state == r::IndexState::kReady, "Axiom planned index drift");
            }
            Require(actual.name == expected.name && actual.primary_key == expected.primary_key &&
                actual.columns.size() == expected.columns.size() && actual.indexes.size() == expected.indexes.size() + planned &&
                actual.foreign_keys.size() == expected.foreign_keys.size(), "Axiom order schema drift");
            for (size_t c = 0; c < actual.columns.size(); ++c)
                Require(actual.columns[c].name == expected.columns[c].name && actual.columns[c].type == expected.columns[c].type &&
                    actual.columns[c].nullable == expected.columns[c].nullable, "Axiom order column drift");
            for (size_t i = 0; i < expected.indexes.size(); ++i) {
                const auto& a = actual.indexes[i]; const auto& e = expected.indexes[i];
                Require(a.name == e.name && a.columns == e.columns && a.include == e.include && a.unique == e.unique &&
                    a.nulls_distinct == e.nulls_distinct && a.state == r::IndexState::kReady, "Axiom order index drift");
            }
            for (size_t i = 0; i < actual.foreign_keys.size(); ++i) {
                const auto& a = actual.foreign_keys[i]; const auto& e = expected.foreign_keys[i];
                Require(a.name == e.name && a.columns == e.columns && a.referenced_table == e.referenced_table &&
                    a.referenced_columns == e.referenced_columns, "Axiom order FK drift");
            }
        }
    }
    class Connection final : public Session {
    public:
        explicit Connection(AxiomEngine& engine) : engine_(engine) {}
        axiom::Status Execute(const Request& request, Outcome* out, bool commit) override {
            std::unique_ptr<r::Transaction> tx; axiom::WriteOptions writes; writes.sync = true;
            auto status = engine_.db_->BeginTransaction(writes, {}, &tx); if (!status.ok()) return status;
            // Preserve parent-first statement order in the four-index arm
            // when FK definitions are omitted, isolating enforcement cost.
            Operations operation(*tx, engine_.tables_, engine_.shape_, engine_.expanded_indexes_);
            status = operation.Execute(request, out, engine_.threshold_);
            if (status.ok() && commit) status = tx->Commit();
            if (!status.ok() || !commit) { const auto rollback = tx->Rollback(); if (!rollback.ok()) return rollback; }
            return status;
        }
        r::Row Get(Table table, const r::Row& key) override {
            std::unique_ptr<r::Transaction> tx; Check(engine_.db_->BeginTransaction({}, {}, &tx));
            r::Row row; Check(tx->Get(engine_.tables_[table], key, &row)); Check(tx->Rollback()); return row;
        }
        std::vector<r::Row> All(Table table) override {
            Require(engine_.shape_.records <= 100003, "full comparison scans are fixture-only");
            std::unique_ptr<r::Transaction> tx; Check(engine_.db_->BeginTransaction({}, {}, &tx));
            std::unique_ptr<r::Cursor> cursor; Check(tx->Scan(engine_.tables_[table], {}, &cursor));
            std::vector<r::Row> rows;
            while (cursor->Valid()) { rows.push_back(cursor->row()); cursor->Next(); }
            Check(cursor->status()); cursor.reset();
            if (engine_.expanded_indexes_) {
                auto expected=rows; std::sort(expected.begin(),expected.end());
                const auto schemas=Schemas(true);
                for (const auto& index:schemas[table].indexes) {
                    Check(tx->ScanIndex(engine_.tables_[table],index.name,{},&cursor)); std::vector<r::Row> actual;
                    while(cursor->Valid()) {actual.push_back(cursor->row());cursor->Next();}
                    Check(cursor->status());cursor.reset();std::sort(actual.begin(),actual.end());
                    Require(actual==expected,"FK supporting index differs from complete base rows");
                }
            }
            Check(tx->Rollback()); return rows;
        }
        IndexProbe ProbeIndex(const IndexBuild& spec, uint64_t value, uint64_t max_order) override {
            std::unique_ptr<r::Transaction> tx; Check(engine_.db_->BeginTransaction({}, {}, &tx));
            r::ScanOptions options; options.lower = options.upper = r::Row{value}; options.upper_inclusive = true;
            options.projection = {2}; // o, carried by the index's primary-key suffix
            std::unique_ptr<r::Cursor> cursor; Check(tx->ScanIndex(engine_.tables_[OrderLine], spec.name, options, &cursor));
            IndexProbe probe;
            for (; cursor->Valid(); cursor->Next()) { ++probe.entries; probe.initial += U(cursor->row()[0]) <= max_order; }
            Check(cursor->status()); Check(tx->Rollback()); return probe;
        }
    private:
        AxiomEngine& engine_;
    };
    std::unique_ptr<Session> Connect() override { return std::make_unique<Connection>(*this); }
    void BuildIndex(const IndexBuild& spec, const std::function<void(uint64_t)>& progress) override {
        r::Schema schema; Check(db_->DescribeTable(tables_[OrderLine], &schema));
        r::Index index; index.name = spec.name;
        for (const auto& name : spec.columns) {
            const auto found = std::find_if(schema.columns.begin(), schema.columns.end(), [&](const auto& c) { return c.name == name; });
            Require(found != schema.columns.end(), "index column missing");
            index.columns.push_back(static_cast<uint32_t>(found - schema.columns.begin()));
        }
        Check(db_->BeginIndex(tables_[OrderLine], index));
        Check(db_->ResumeIndex(tables_[OrderLine], spec.name, progress));
    }
    void DropIndex(const IndexBuild& spec) override { Check(db_->DropIndex(tables_[OrderLine], spec.name)); }
    std::string IndexBuildMethod() const override { return "BeginIndex+ResumeIndex: parallel range batches up to the WAL envelope, durable at READY; writes continue"; }
    // One cursor reads its run one page group at a time, so a full count walks
    // 64 disjoint item ranges of the index and 64 warehouse ranges of the table
    // on parallel read transactions. No writer runs during validation.
    std::pair<uint64_t, uint64_t> CountIndexAndTable(const IndexBuild& spec) override {
        constexpr uint64_t kRanges = 64;
        struct Range { bool index; std::optional<uint64_t> lower, upper; };
        std::vector<Range> ranges;
        for (const bool index : {true, false}) {
            const uint64_t span = index ? shape_.items : shape_.warehouses;
            for (uint64_t n = 0; n < kRanges; ++n) {
                Range range{index, std::nullopt, std::nullopt};
                if (n) range.lower = 1 + span * n / kRanges;
                if (n + 1 < kRanges) range.upper = 1 + span * (n + 1) / kRanges;
                if (range.lower && range.upper && *range.lower >= *range.upper) continue; // empty
                ranges.push_back(range);
            }
        }
        std::atomic<size_t> next{0}; std::atomic<uint64_t> entries{0}, rows{0};
        std::vector<std::future<void>> jobs;
        for (size_t t = 0; t < 16; ++t) jobs.push_back(std::async(std::launch::async, [&] {
            for (size_t n; (n = next.fetch_add(1)) < ranges.size();) {
                const auto& range = ranges[n];
                std::unique_ptr<r::Transaction> tx; Check(db_->BeginTransaction({}, {}, &tx));
                r::ScanOptions options; options.projection = {0};
                if (range.lower) options.lower = r::Row{*range.lower};
                if (range.upper) options.upper = r::Row{*range.upper};
                std::unique_ptr<r::Cursor> cursor; uint64_t count = 0;
                Check(range.index ? tx->ScanIndex(tables_[OrderLine], spec.name, options, &cursor)
                                  : tx->Scan(tables_[OrderLine], options, &cursor));
                for (; cursor->Valid(); cursor->Next()) ++count;
                Check(cursor->status()); Check(tx->Rollback());
                (range.index ? entries : rows) += count;
            }
        }));
        for (auto& job : jobs) job.get();
        return {entries.load(), rows.load()};
    }
    void Load(size_t callers) override {
        // Derive the encoded-byte transaction envelope from the established
        // WAL flush budget. There is no invented fixed record batch capacity.
        Require(load_bytes_ != 0, "recorded load byte envelope is required");
        std::array<uint64_t, 10> charges{};
        for (size_t t = 1; t < charges.size(); ++t) {
            // New tables use compact storage. Derive the charge from the real
            // encoder, keeping the same WAL byte envelope and conservative
            // native framing allowance used by the validated loader.
            namespace codec = r::detail;
            r::Schema schema; Check(db_->DescribeTable(tables_[t], &schema));
            r::Row sample;
            for (const auto& column : schema.columns) {
                if (column.type == r::Type::kBytes) sample.emplace_back(std::string(shape_.value_bytes - 1 - value_fields[t] * 8, '\0'));
                else if (column.type == r::Type::kInt64) sample.emplace_back(int64_t{0});
                else sample.emplace_back(uint64_t{0});
            }
            std::vector<uint32_t> stored;
            for (auto column : codec::AllColumns(schema))
                if (std::find(schema.primary_key.begin(), schema.primary_key.end(), column) == schema.primary_key.end()) stored.push_back(column);
            codec::ValueLayout layout; layout.Compile(schema, stored);
            std::string value, primary; Check(codec::EncodeValue(schema, layout, sample, &value));
            Check(codec::EncodeTuple(schema, schema.primary_key, codec::Select(sample, schema.primary_key), true, &primary));
            charges[t] = 8 + codec::RowPrefix(tables_[t], 2).size() + primary.size() + value.size() + 32;
            for (const auto& index : schema.indexes) {
                Require(!index.unique, "order workload index kind changed");
                std::vector<uint32_t> suffix;
                for (auto column : schema.primary_key)
                    if (std::find(index.columns.begin(), index.columns.end(), column) == index.columns.end()) suffix.push_back(column);
                std::string indexed, owner; Check(codec::EncodeTuple(schema, index.columns, codec::Select(sample, index.columns), true, &indexed));
                Check(codec::EncodeTuple(schema, suffix, codec::Select(sample, suffix), true, &owner));
                layout.Compile(schema, index.include); Check(codec::EncodeValue(schema, layout, sample, &value));
                charges[t] += 8 + codec::IndexPrefix(tables_[t], index.id, 2).size() + indexed.size() + owner.size() + value.size() + 32;
            }
        }
        if (expanded_indexes_) {
            // Keep the FK run's exact load scheduling and transaction limits
            // for its four-index/no-enforcement ablation. Only catalog FK
            // definitions differ; this does not bypass an enabled constraint.
            std::array<uint64_t, 10> limits{};
            for (size_t t = 1; t < limits.size(); ++t) {
                Require(charges[t] <= load_bytes_, "FK row exceeds established WAL envelope");
                limits[t] = load_bytes_ / charges[t];
            }
            Emit({{"event","load-plan"},{"encoded_transaction_envelope_bytes",load_bytes_},{"encoded_bytes_per_row",charges}});
            ForeignKeyLoad(shape_, callers, limits, [&](size_t) {
                return [&](Table table, uint64_t first, uint64_t end) {
                    std::unique_ptr<r::Transaction> tx; Check(db_->BeginTransaction({}, {}, &tx));
                    for (auto n = first; n < end; ++n) Check(tx->Insert(tables_[table], InitialInTable(shape_, table, n).row));
                    Check(tx->Commit());
                };
            });
            return;
        }
        struct alignas(64) State { std::unique_ptr<r::Transaction> tx; uint64_t bytes = 0; };
        std::vector<State> states(callers);
        const auto claim_limit = std::max<uint64_t>(1, load_bytes_ / *std::max_element(charges.begin(), charges.end()));
        const auto load = ConcurrentLoadPhase("load", callers, shape_.records, [&](size_t caller) {
            auto* state = &states[caller];
            return [&, state](uint64_t ordinal, Latency& latency) {
                const auto begin = Ns(); auto row = Initial(shape_, ordinal);
                if (row.entries) {
                    if (state->tx && state->bytes + charges[row.table] > load_bytes_) {
                        Check(state->tx->Commit()); state->tx.reset(); state->bytes = 0;
                    }
                    if (!state->tx) Check(db_->BeginTransaction({}, {}, &state->tx));
                    Check(state->tx->Insert(tables_[row.table], row.row)); state->bytes += charges[row.table];
                }
                latency.Add(Ns() - begin); return uint64_t{row.entries};
            };
        }, [&](size_t caller) {
            auto& state = states[caller];
            if (state.tx) { Check(state.tx->Commit()); state.tx.reset(); }
        }, claim_limit);
        Require(load.keys == shape_.records, "automatic-index load count mismatch");
        Emit({{"event","phase"},{"phase","load"},{"seconds",load.seconds},{"records",load.keys},
              {"entries_s",load.keys/load.seconds},{"callers",callers},{"encoded_transaction_envelope_bytes",load_bytes_},{"load_scheduling","shared-chunks-v2"},
              {"caller_calls",load.caller_calls},{"caller_seconds",load.caller_seconds}});
    }
    void Flush() override { Check(db_->Flush()); }
    Json Resources() override {
        std::string text; Require(db_->GetProperty("axiom.stats", &text), "Axiom stats unavailable");
        auto result = Json::parse(text); const auto pool = mount_->stats();
        result["shared_pool_allocated_bytes"] = pool.allocated_bytes;
        result["shared_pool_capacity_bytes"] = pool.capacity_bytes; return result;
    }
    void Close() override { if (db_) { Check(db_->Close()); db_.reset(); } mount_.reset(); }
private:
    Shape shape_;
    uint64_t threshold_, load_bytes_;
    const bool foreign_keys_;
    const bool expanded_indexes_;
    std::unique_ptr<axiom::storage::Mount> mount_;
    std::unique_ptr<r::Database> db_;
    std::array<r::TableId, 10> tables_{};
};

class PgConnection {
public:
    using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;
    explicit PgConnection(const std::string& connection) : db_(PQconnectdb(connection.c_str()), PQfinish) {
        Require(db_ && PQstatus(db_.get()) == CONNECTION_OK, db_ ? PQerrorMessage(db_.get()) : "libpq allocation failed");
        Exec("SET default_transaction_isolation='repeatable read'; SET synchronous_commit=on");
    }
    Result Exec(const std::string& sql) {
        Result result(PQexec(db_.get(), sql.c_str()), PQclear); Check(Status(result.get())); return result;
    }
    static axiom::Status Status(PGresult* result) {
        if (!result) return axiom::Status::IOError("libpq returned no result");
        const auto code = PQresultStatus(result);
        if (code == PGRES_TUPLES_OK || code == PGRES_COMMAND_OK) return {};
        const char* state = PQresultErrorField(result, PG_DIAG_SQLSTATE);
        if (state && (!std::strcmp(state,"40001") || !std::strcmp(state,"40P01")))
            return axiom::Status::Busy(PQresultErrorMessage(result));
        return axiom::Status::IOError(PQresultErrorMessage(result));
    }
    void Prepare(const std::string& name, const std::string& sql, int count) {
        Result result(PQprepare(db_.get(), name.c_str(), sql.c_str(), count, nullptr), PQclear); Check(Status(result.get()));
    }
    Result Prepared(const std::string& name, const std::vector<std::string>& parameters) {
        std::vector<const char*> values; for (const auto& value : parameters) values.push_back(value.c_str());
        return Result(PQexecPrepared(db_.get(), name.c_str(), values.size(), values.data(), nullptr, nullptr, 0), PQclear);
    }
private:
    std::unique_ptr<PGconn, decltype(&PQfinish)> db_;
};
class PostgresEngine final : public Engine {
public:
    PostgresEngine(const std::string& connection, const Shape& shape, uint64_t threshold,
                   const std::string& schema_path, bool fresh, bool foreign_keys = false)
        : connection_(connection), shape_(shape), foreign_keys_(foreign_keys), control_(connection) {
        if (fresh) {
            std::ifstream input(schema_path); Require(bool(input), "PostgreSQL schema file unavailable");
            std::string sql(std::istreambuf_iterator<char>(input), {});
            if (foreign_keys_) ParentFirstNewOrder(&sql, true);
            control_.Exec(sql);
            if (foreign_keys_) for (const auto& statement : ForeignKeyDdl()) control_.Exec(statement);
            std::string values;
            for (const auto n : {shape.warehouses,shape.districts,shape.customers,shape.items,
                shape.initial_orders,shape.lines,shape.stock_window,threshold,uint64_t(shape.value_bytes)}) {
                if (!values.empty()) values += ',';
                values += std::to_string(n);
            }
            control_.Exec("INSERT INTO bench_shape VALUES(" + values + ")");
        }
        VerifySchema();
    }
    class Connection final : public Session {
    public:
        explicit Connection(PostgresEngine& engine) : engine_(engine), db_(engine.connection_) {
            db_.Prepare("new_order", "SELECT * FROM bench_new_order($1,$2,$3)", 3);
            db_.Prepare("payment", "SELECT * FROM bench_payment($1,$2,$3,$4,$5)", 5);
            db_.Prepare("order_status", "SELECT * FROM bench_order_status($1,$2,$3)", 3);
            db_.Prepare("delivery", "SELECT * FROM bench_delivery($1,$2,$3)", 3);
            db_.Prepare("stock_level", "SELECT * FROM bench_stock_level($1,$2)", 2);
        }
        axiom::Status Execute(const Request& request, Outcome* out, bool commit) override {
            const std::array<const char*,5> queries{"new_order","payment","order_status","delivery","stock_level"};
            std::vector<std::string> parameters{std::to_string(request.warehouse),std::to_string(request.district)};
            if (request.kind == Kind::NewOrder || request.kind == Kind::Payment || request.kind == Kind::OrderStatus)
                parameters.push_back(std::to_string(request.customer));
            if (request.kind == Kind::Payment) { parameters.push_back(std::to_string(request.amount)); parameters.push_back(std::to_string(request.identity)); }
            if (request.kind == Kind::Delivery) parameters.push_back(std::to_string(request.identity));
            if (!commit) db_.Exec("BEGIN ISOLATION LEVEL REPEATABLE READ");
            auto result = db_.Prepared(queries[static_cast<unsigned>(request.kind)], parameters);
            const auto status = PgConnection::Status(result.get());
            if (!commit) db_.Exec("ROLLBACK");
            if (!status.ok()) return status;
            if (PQntuples(result.get()) != 1 || PQnfields(result.get()) != 2)
                return axiom::Status::Corruption("PostgreSQL business result shape");
            out->order = std::stoull(PQgetvalue(result.get(),0,0)); out->amount = std::stoull(PQgetvalue(result.get(),0,1)); return {};
        }
        r::Row Get(Table table, const r::Row& key) override {
            const auto schema = Schemas()[table]; std::string where;
            for (size_t n = 0; n < key.size(); ++n) {
                if (n) where += " AND ";
                where += schema.columns[n].name + "=" + std::to_string(U(key[n]));
            }
            auto result = db_.Exec("SELECT * FROM " + std::string(names[table]) + " WHERE " + where);
            Require(PQntuples(result.get()) == 1, "PostgreSQL required row missing"); return Decode(table, result.get(), 0);
        }
        std::vector<r::Row> All(Table table) override {
            Require(engine_.shape_.records <= 100003, "full comparison scans are fixture-only");
            std::string order;
            for (unsigned n = 0; n < primary_fields[table]; ++n) { if (n) order += ','; order += std::to_string(n+1); }
            auto result = db_.Exec("SELECT * FROM " + std::string(names[table]) + " ORDER BY " + order);
            std::vector<r::Row> rows;
            for (int n = 0; n < PQntuples(result.get()); ++n) rows.push_back(Decode(table, result.get(), n));
            return rows;
        }
        IndexProbe ProbeIndex(const IndexBuild& spec, uint64_t value, uint64_t max_order) override {
            db_.Exec("SET enable_seqscan=off; SET enable_bitmapscan=off");
            const auto column = spec.columns.at(0), where = " FROM order_lines WHERE " + column + "=" + std::to_string(value);
            auto plan = db_.Exec("EXPLAIN SELECT o" + where); std::string text;
            for (int n = 0; n < PQntuples(plan.get()); ++n) text += PQgetvalue(plan.get(), n, 0);
            Require(text.find(spec.name) != std::string::npos, "PostgreSQL probe did not use the built index");
            auto result = db_.Exec("SELECT count(*), count(*) FILTER (WHERE o<=" + std::to_string(max_order) + ")" + where);
            db_.Exec("RESET enable_seqscan; RESET enable_bitmapscan");
            return {std::stoull(PQgetvalue(result.get(), 0, 0)), std::stoull(PQgetvalue(result.get(), 0, 1))};
        }
    private:
        r::Row Decode(Table table, PGresult* result, int n) {
            const auto schema = Schemas()[table]; r::Row row;
            Require(PQnfields(result) == int(schema.columns.size()), "PostgreSQL row shape differs from Axiom");
            for (size_t c = 0; c < schema.columns.size(); ++c) {
                Require(!PQgetisnull(result,n,c), "unexpected PostgreSQL NULL"); const char* value = PQgetvalue(result,n,c);
                if (schema.columns[c].type == r::Type::kInt64) row.emplace_back(int64_t(std::stoll(value)));
                else if (schema.columns[c].type == r::Type::kUint64) row.emplace_back(uint64_t(std::stoull(value)));
                else {
                    size_t size = 0; unsigned char* bytes = PQunescapeBytea(reinterpret_cast<const unsigned char*>(value), &size);
                    Require(bytes != nullptr, "invalid PostgreSQL bytea"); row.emplace_back(std::string(reinterpret_cast<char*>(bytes), size)); PQfreemem(bytes);
                }
            }
            return row;
        }
        PostgresEngine& engine_;
        PgConnection db_;
    };
    std::unique_ptr<Session> Connect() override { return std::make_unique<Connection>(*this); }
    void Load(size_t callers) override {
        const auto W=shape_.warehouses,D=shape_.districts,C=shape_.customers,I=shape_.items,O=shape_.initial_orders,L=shape_.lines;
        const std::array<uint64_t,10> counts{0,W,W*D,W*D*C,I,W*I,W*D*O,W*D*O*L,W*D*O,0};
        std::array<std::unique_ptr<LoadWorkQueue>,10> queues;
        const auto memory=control_.Exec("SELECT pg_size_bytes(current_setting('work_mem'))");
        const auto statement_bytes=uint64_t(std::stoull(PQgetvalue(memory.get(),0,0)));
        if (foreign_keys_) {
            std::array<uint64_t, 10> limits{};
            for (size_t t = 1; t < limits.size(); ++t)
                limits[t] = std::max<uint64_t>(1, statement_bytes / LogicalLoadBytes(shape_, Table(t), true));
            Emit({{"event","load-plan"},{"statement_byte_reference",statement_bytes}});
            ForeignKeyLoad(shape_, callers, limits, [&](size_t) {
                auto db = std::make_shared<PgConnection>(connection_);
                return [db](Table table, uint64_t first, uint64_t end) {
                    const auto result = db->Exec("SELECT bench_load_chunk(" + std::to_string(table) + "," +
                        std::to_string(first) + "," + std::to_string(end) + ")");
                    // The retained function counts only its original index;
                    // ForeignKeyLoad accounts for all enabled indexes.
                    Require(std::stoull(PQgetvalue(result.get(),0,0)) == (end-first)*(table==Order?2:1), "PostgreSQL FK chunk count");
                };
            });
            return;
        }
        Json chunks=Json::object();
        for (size_t t=1;t<9;++t) {
            const auto bytes=primary_fields[t]*sizeof(uint64_t)+(t==NewOrder?0:shape_.value_bytes)+
                (t==Order?4*sizeof(uint64_t):0);
            queues[t]=std::make_unique<LoadWorkQueue>(counts[t],callers,std::max<uint64_t>(1,statement_bytes/bytes));
            chunks[names[t]]=queues[t]->chunk();
        }
        Emit({{"event","load-scheduling"},{"policy","shared-chunks-v2"},{"chunk_rows",chunks},
              {"transaction_scope","one transaction per loader"},{"statement_byte_reference",statement_bytes}});
        std::atomic<uint64_t> completed{0}; std::atomic<bool> cancel{false};
        std::vector<std::future<uint64_t>> jobs; const auto begin = Ns();
        for (size_t c = 0; c < callers; ++c) jobs.push_back(std::async(std::launch::async, [&] {
            try {
                PgConnection db(connection_); db.Exec("BEGIN"); uint64_t count=0;
                for (const auto t:{Item,Warehouse,Stock,District,Customer,Order,NewOrder,OrderLine}) {
                    uint64_t first,end;
                    while (!cancel.load(std::memory_order_relaxed) && queues[t]->Claim(first,end)) {
                        auto result=db.Exec("SELECT bench_load_chunk("+std::to_string(t)+","+
                            std::to_string(first)+","+std::to_string(end)+")");
                        const auto n=uint64_t(std::stoull(PQgetvalue(result.get(),0,0)));
                        Require(n==(end-first)*(t==Order?2:1),"PostgreSQL load chunk count mismatch");
                        count+=n; completed.fetch_add(n,std::memory_order_relaxed);
                    }
                }
                if (cancel.load(std::memory_order_relaxed)) { db.Exec("ROLLBACK"); return uint64_t{0}; }
                db.Exec("COMMIT"); return count;
            } catch (...) { cancel.store(true,std::memory_order_relaxed); throw; }
        }));
        uint64_t count = 0; std::exception_ptr error;
        for (auto& job : jobs) {
            while (job.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
                Emit({{"event","progress"},{"phase","load"},{"completed",completed.load()},
                    {"seconds",(Ns()-begin)/1e9},{"progress_unit","entries executed; worker commits may be pending"}});
            try { count += job.get(); } catch (...) { if (!error) error = std::current_exception(); }
        }
        if (error) std::rethrow_exception(error);
        Require(count == shape_.records, "PostgreSQL initial entry count mismatch"); const auto seconds = (Ns()-begin)/1e9;
        Emit({{"event","phase"},{"phase","load"},{"seconds",seconds},{"records",count},{"entries_s",count/seconds},{"callers",callers},
            {"load_scheduling","shared-chunks-v2"},
            {"load_method","native INSERT SELECT, shared disjoint chunks, automatic indexes"}});
    }
    void Flush() override { control_.Exec("CHECKPOINT"); control_.Exec("ANALYZE"); }
    void BuildIndex(const IndexBuild& spec, const std::function<void(uint64_t)>&) override {
        // Own connection: the build may run while Mixed uses control_ for Resources().
        PgConnection db(connection_);
        db.Exec("CREATE INDEX CONCURRENTLY " + spec.name + " ON order_lines(" + IndexColumns(spec) + ")");
        auto state = db.Exec("SELECT indisvalid AND indisready FROM pg_index WHERE indexrelid='" + spec.name + "'::regclass");
        Require(PQntuples(state.get()) == 1 && std::string(PQgetvalue(state.get(), 0, 0)) == "t", "PostgreSQL concurrent index is not valid");
    }
    void DropIndex(const IndexBuild& spec) override { control_.Exec("DROP INDEX CONCURRENTLY " + spec.name); }
    std::string IndexBuildMethod() const override { return "CREATE INDEX CONCURRENTLY; writes continue"; }
    std::pair<uint64_t, uint64_t> CountIndexAndTable(const IndexBuild& spec) override {
        // Only the built index leads with these columns; forbid heap and bitmap plans.
        control_.Exec("SET enable_seqscan=off; SET enable_bitmapscan=off");
        auto plan = control_.Exec("EXPLAIN SELECT count(" + spec.columns.at(0) + ") FROM order_lines WHERE " + spec.columns.at(0) + ">=0");
        std::string text; for (int n = 0; n < PQntuples(plan.get()); ++n) text += PQgetvalue(plan.get(), n, 0);
        Require(text.find(spec.name) != std::string::npos, "PostgreSQL count did not use the built index");
        auto entries = control_.Exec("SELECT count(" + spec.columns.at(0) + ") FROM order_lines WHERE " + spec.columns.at(0) + ">=0");
        control_.Exec("RESET enable_seqscan; RESET enable_bitmapscan");
        auto rows = control_.Exec("SELECT count(*) FROM order_lines");
        return {std::stoull(PQgetvalue(entries.get(), 0, 0)), std::stoull(PQgetvalue(rows.get(), 0, 0))};
    }
    Json Resources() override {
        auto result = control_.Exec("SELECT pg_database_size(current_database()),version(),current_setting('shared_buffers'),"
            "current_setting('fsync'),current_setting('full_page_writes'),current_setting('synchronous_commit'),"
            "current_setting('default_transaction_isolation')");
        return {{"database_bytes",std::stoull(PQgetvalue(result.get(),0,0))},{"version",PQgetvalue(result.get(),0,1)},
            {"shared_buffers",PQgetvalue(result.get(),0,2)},{"fsync",PQgetvalue(result.get(),0,3)},
            {"full_page_writes",PQgetvalue(result.get(),0,4)},{"synchronous_commit",PQgetvalue(result.get(),0,5)},
            {"default_transaction_isolation",PQgetvalue(result.get(),0,6)}};
    }
    void Close() override {} // connection destruction; controller owns server shutdown/restart
private:
    void VerifySchema() {
        const auto constraints = control_.Exec(
            "SELECT c.conname||':'||t.relname||':'||"
            "(SELECT string_agg(a.attname,',' ORDER BY k.n) FROM unnest(c.conkey) WITH ORDINALITY k(id,n) JOIN pg_attribute a ON a.attrelid=c.conrelid AND a.attnum=k.id)||':'||p.relname||':'||"
            "(SELECT string_agg(a.attname,',' ORDER BY k.n) FROM unnest(c.confkey) WITH ORDINALITY k(id,n) JOIN pg_attribute a ON a.attrelid=c.confrelid AND a.attnum=k.id),"
            "c.confupdtype='r' AND c.confdeltype='r' AND c.confmatchtype='s' AND NOT c.condeferrable AND c.convalidated "
            "FROM pg_constraint c JOIN pg_class t ON t.oid=c.conrelid JOIN pg_class p ON p.oid=c.confrelid "
            "JOIN pg_namespace n ON n.oid=t.relnamespace WHERE n.nspname='public' AND c.contype='f'");
        std::set<std::string> actual;
        for (int row = 0; row < PQntuples(constraints.get()); ++row) {
            Require(std::string(PQgetvalue(constraints.get(),row,1)) == "t", "PostgreSQL FK mode drift");
            actual.insert(PQgetvalue(constraints.get(),row,0));
        }
        Require(actual == ForeignKeyCatalogRows(foreign_keys_), "PostgreSQL FK schema drift");
        const auto indexes = control_.Exec(
            "SELECT i.relname||':'||t.relname||':'||"
            "(SELECT string_agg(a.attname,',' ORDER BY k.n) FROM unnest(x.indkey) WITH ORDINALITY k(id,n) JOIN pg_attribute a ON a.attrelid=t.oid AND a.attnum=k.id),"
            "x.indisvalid AND x.indisready AND NOT x.indisunique "
            "FROM pg_index x JOIN pg_class i ON i.oid=x.indexrelid JOIN pg_class t ON t.oid=x.indrelid "
            "JOIN pg_namespace n ON n.oid=t.relnamespace WHERE n.nspname='public' AND NOT x.indisprimary");
        actual.clear();
        for (int row = 0; row < PQntuples(indexes.get()); ++row) {
            Require(std::string(PQgetvalue(indexes.get(),row,1)) == "t", "PostgreSQL index mode drift");
            actual.insert(PQgetvalue(indexes.get(),row,0));
        }
        Require(IndexRowsMatch(actual, IndexCatalogRows(foreign_keys_)), "PostgreSQL index schema drift");
        auto checks = control_.Exec("SELECT current_setting('session_replication_role')='origin'");
        Require(std::string(PQgetvalue(checks.get(),0,0)) == "t", "PostgreSQL FK triggers bypassed");
    }
    std::string connection_;
    Shape shape_;
    const bool foreign_keys_;
    PgConnection control_;
};
} // namespace relational_comparison
