#pragma once
#include "order_engines.h"
#include "sqlite_checkpoint.h"
#include <sqlite3.h>
#include <filesystem>

namespace relational_comparison {
class SQLiteError : public std::runtime_error {
public:
    explicit SQLiteError(sqlite3* db) : std::runtime_error(sqlite3_errmsg(db)), code(sqlite3_extended_errcode(db)) {}
    bool Busy() const { return (code & 255) == SQLITE_BUSY || (code & 255) == SQLITE_LOCKED; }
    int code;
};
class SQLiteConnection {
public:
    struct Finalize { void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); } };
    using Statement = std::unique_ptr<sqlite3_stmt, Finalize>;
    class Query {
    public:
        Query(sqlite3* db, sqlite3_stmt* stmt, std::initializer_list<uint64_t> values = {}) : db_(db), stmt_(stmt) {
            sqlite3_reset(stmt_); sqlite3_clear_bindings(stmt_);
            Require(sqlite3_bind_parameter_count(stmt_) == int(values.size()), "SQLite parameter count");
            int n = 0;
            for (auto value : values) {
                Require(value <= uint64_t(INT64_MAX), "SQLite workload integer exceeds signed domain");
                if (sqlite3_bind_int64(stmt_, ++n, sqlite3_int64(value)) != SQLITE_OK) throw SQLiteError(db_);
            }
        }
        Query(const Query&) = delete;
        ~Query() { sqlite3_reset(stmt_); }
        bool Next() {
            const auto rc = sqlite3_step(stmt_);
            if (rc == SQLITE_ROW) return true;
            if (rc != SQLITE_DONE) throw SQLiteError(db_);
            return false;
        }
        int64_t Int(int column = 0) const {
            Require(sqlite3_column_type(stmt_, column) == SQLITE_INTEGER, "SQLite noninteger result");
            return sqlite3_column_int64(stmt_, column);
        }
        uint64_t Number(int column = 0) const {
            const auto value = Int(column); Require(value >= 0, "SQLite unexpected negative integer"); return uint64_t(value);
        }
        std::string Text(int column = 0) const {
            Require(sqlite3_column_type(stmt_, column) == SQLITE_TEXT, "SQLite nontext result");
            return {reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column)), size_t(sqlite3_column_bytes(stmt_, column))};
        }
        r::Row Row(const r::Schema& schema) const {
            Require(sqlite3_column_count(stmt_) == int(schema.columns.size()), "SQLite row shape drift");
            r::Row row; row.reserve(schema.columns.size());
            for (size_t c = 0; c < schema.columns.size(); ++c) {
                if (schema.columns[c].type == r::Type::kUint64) row.emplace_back(Number(c));
                else if (schema.columns[c].type == r::Type::kInt64) row.emplace_back(Int(c));
                else {
                    Require(sqlite3_column_type(stmt_, c) == SQLITE_BLOB, "SQLite expected BLOB");
                    const auto size = sqlite3_column_bytes(stmt_, c);
                    const auto* bytes = static_cast<const char*>(sqlite3_column_blob(stmt_, c));
                    row.emplace_back(size ? std::string(bytes, size) : std::string());
                }
            }
            return row;
        }
    private:
        sqlite3* db_; sqlite3_stmt* stmt_;
    };
    SQLiteConnection(const std::string& path, const Json& profile, bool fresh = false,
                     SQLiteCheckpointStats* checkpoint_stats = nullptr) {
        Require(path != ":memory:" && std::filesystem::path(path).is_absolute(), "SQLite requires an absolute disk path");
        Require(std::string(sqlite3_libversion()) == profile.at("version"), "SQLite version drift");
        sqlite3* db = nullptr;
        // Each connection belongs to one caller; SQLite still supplies all
        // cross-connection WAL/file locking. No shared-cache or harness mutex.
        const auto rc = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX |
            (fresh ? SQLITE_OPEN_CREATE : 0), nullptr);
        db_.reset(db); if (rc != SQLITE_OK) throw SQLiteError(db);
        sqlite3_extended_result_codes(db, 1);
        Require(sqlite3_busy_timeout(db, profile.at("pragmas").at("busy_timeout")) == SQLITE_OK, "SQLite busy timeout");
        if (fresh) { auto s = Prepare("PRAGMA journal_mode=WAL"); Query q(get(), s.get()); Require(q.Next() && q.Text() == "wal", "SQLite WAL activation"); }
        Exec("PRAGMA synchronous=FULL"); Exec("PRAGMA foreign_keys=ON");
        if (profile.value("checkpoint_mode", std::string("passive")) == "restart") {
            const auto pages = profile.at("checkpoint_pages").get<int>();
            Require(pages > 0, "SQLite checkpoint threshold missing");
            checkpoint_.Install(db, pages, checkpoint_stats);
        }
        for (auto it = profile.at("pragmas").begin(); it != profile.at("pragmas").end(); ++it) {
            auto s = Prepare("PRAGMA " + it.key()); Query q(get(), s.get()); Require(q.Next(), "SQLite pragma missing");
            const auto actual = it.value().is_string() ? Json(q.Text()) : Json(q.Int());
            if(actual != it.value())throw std::runtime_error("SQLite effective pragma drift: " + it.key());
        }
        const auto* filename = sqlite3_db_filename(get(), "main");
        Require(filename && std::filesystem::equivalent(filename, path), "SQLite database path drift");
    }
    sqlite3* get() const { return db_.get(); }
    Statement Prepare(const std::string& sql) {
        sqlite3_stmt* stmt = nullptr;
        const auto rc = sqlite3_prepare_v3(get(), sql.c_str(), int(sql.size()), SQLITE_PREPARE_PERSISTENT, &stmt, nullptr);
        Statement result(stmt); if (rc != SQLITE_OK) throw SQLiteError(get()); return result;
    }
    void Exec(const std::string& sql) { auto s = Prepare(sql); Query q(get(), s.get()); while (q.Next()) {} }
    int64_t Scalar(const std::string& sql) { auto s = Prepare(sql); Query q(get(), s.get()); Require(q.Next(), "SQLite scalar missing"); const auto n=q.Int(); Require(!q.Next(), "SQLite scalar cardinality"); return n; }
    void Rollback() { if (!sqlite3_get_autocommit(get())) Exec("ROLLBACK"); }
private:
    struct Close { void operator()(sqlite3* db) const { sqlite3_close(db); } };
    SQLiteRestartCheckpoint checkpoint_;
    std::unique_ptr<sqlite3, Close> db_;
};

class SQLiteEngine final : public Engine {
    enum Sql : size_t { BeginRead, BeginWrite, Commit, Rollback, DistrictNext, DistrictAdvance, CustomerExists,
        ItemPrice, StockUpdate, OrderInsert, LineInsert, QueueInsert, WarehousePay, DistrictPay, CustomerPay,
        HistoryInsert, LatestOrder, OrderDetails, LineSum, FirstQueue, OrderDeliver, LinesDeliver,
        CustomerDeliver, QueueDelete, StockCount, SqlCount };
public:
    SQLiteEngine(std::string path, const Shape& shape, uint64_t threshold, Json profile, bool fresh)
        : path_(std::move(path)), shape_(shape), threshold_(threshold), profile_(std::move(profile)),
          schemas_(Schemas(true)), control_(std::make_unique<SQLiteConnection>(path_,profile_,fresh,&checkpoint_stats_)) {
        auto ddl = Ddl();
        if (fresh) {
            control_->Exec("BEGIN IMMEDIATE");
            try {
                for (const auto& entry : ddl) if(entry.second.rfind("CREATE TABLE ",0)==0)control_->Exec(entry.second);
                for (const auto& entry : ddl) if(entry.second.rfind("CREATE INDEX ",0)==0)control_->Exec(entry.second);
                control_->Exec("INSERT INTO bench_shape VALUES(" + ShapeValues() + ")"); control_->Exec("COMMIT");
            } catch (...) { control_->Rollback(); throw; }
        }
        auto s = control_->Prepare("SELECT name,sql FROM sqlite_schema WHERE name NOT LIKE 'sqlite_%' AND type IN ('table','index')");
        SQLiteConnection::Query q(control_->get(),s.get()); std::map<std::string,std::string> actual;
        while(q.Next()) actual.emplace(q.Text(0),q.Text(1));
        Require(actual == ddl,"SQLite table/index/FK schema drift");
        Require(control_->Scalar("SELECT count(*) FROM bench_shape WHERE (w,d,c,i,o,l,window,threshold,value_bytes)=("+ShapeValues()+")") == 1,
            "SQLite stored workload shape drift");
        const auto pad = [&](Table t) { return "zeroblob("+std::to_string(shape_.value_bytes-1-value_fields[t]*8)+")"; };
        sql_ = {"BEGIN", "BEGIN IMMEDIATE", "COMMIT", "ROLLBACK",
            "SELECT next_order FROM districts WHERE w=?1 AND d=?2",
            "UPDATE districts SET next_order=next_order+1 WHERE w=?1 AND d=?2",
            "SELECT 1 FROM customers WHERE w=?1 AND d=?2 AND c=?3",
            "SELECT price FROM items WHERE i=?1",
            "UPDATE stocks SET quantity=CASE WHEN quantity>=15 THEN quantity-5 ELSE quantity+86 END,ytd=ytd+5,orders=orders+1 WHERE w=?1 AND i=?2",
            "INSERT INTO orders VALUES(?1,?2,?3,?4,0,"+std::to_string(shape_.lines)+","+pad(Order)+")",
            "INSERT INTO order_lines VALUES(?1,?2,?3,?4,?5,5,?6,0,0,"+pad(OrderLine)+")",
            "INSERT INTO new_orders VALUES(?1,?2,?3)",
            "UPDATE warehouses SET ytd=ytd+?2 WHERE w=?1",
            "UPDATE districts SET ytd=ytd+?3 WHERE w=?1 AND d=?2",
            "UPDATE customers SET balance=balance-?4,payments=payments+1 WHERE w=?1 AND d=?2 AND c=?3",
            "INSERT INTO histories VALUES(?1,?2,?3,?4,?5,"+pad(History)+")",
            "SELECT o FROM orders WHERE w=?1 AND d=?2 AND c=?3 ORDER BY o DESC LIMIT 1",
            "SELECT c,carrier,lines FROM orders WHERE w=?1 AND d=?2 AND o=?3",
            "SELECT coalesce(sum(amount),0),count(*) FROM order_lines WHERE w=?1 AND d=?2 AND o=?3",
            "SELECT o FROM new_orders WHERE w=?1 AND d=?2 ORDER BY o LIMIT 1",
            "UPDATE orders SET carrier=?4 WHERE w=?1 AND d=?2 AND o=?3",
            "UPDATE order_lines SET delivered=1,carrier=?4 WHERE w=?1 AND d=?2 AND o=?3",
            "UPDATE customers SET balance=balance+?4,deliveries=deliveries+1 WHERE w=?1 AND d=?2 AND c=?3",
            "DELETE FROM new_orders WHERE w=?1 AND d=?2 AND o=?3",
            "SELECT count(DISTINCT l.i) FROM order_lines l JOIN stocks s ON s.w=l.w AND s.i=l.i WHERE l.w=?1 AND l.d=?2 AND l.o>=?3 AND l.o<?4 AND s.quantity<?5"};
    }
    class Connection final : public Session {
    public:
        explicit Connection(SQLiteEngine& engine) : engine_(engine), db_(engine.path_,engine.profile_,false,&engine.checkpoint_stats_) {
            for(size_t n=0;n<SqlCount;++n) statements_[n]=db_.Prepare(engine.sql_[n]);
        }
        axiom::Status Execute(const Request& request, Outcome* out, bool commit) override {
            try {
                const auto w=request.warehouse,d=request.district,c=request.customer;
                Run(request.kind==Kind::OrderStatus || request.kind==Kind::StockLevel ? BeginRead : BeginWrite);
                switch(request.kind) {
                case Kind::NewOrder: {
                    const auto order=One(DistrictNext,{w,d}); Require(order && order<uint64_t(INT64_MAX),"SQLite order ID exhausted");
                    Change(DistrictAdvance,{w,d}); Require(One(CustomerExists,{w,d,c})==1,"SQLite customer absent");
                    Change(OrderInsert,{w,d,order,c});
                    for(uint64_t l=1;l<=engine_.shape_.lines;++l) {
                        const auto item=engine_.shape_.ItemForLine(order,l),price=One(ItemPrice,{item});
                        Change(StockUpdate,{w,item}); Change(LineInsert,{w,d,order,l,item,price*Shape::OrderQuantity});
                    }
                    Change(QueueInsert,{w,d,order}); out->order=order; break;
                }
                case Kind::Payment:
                    Require(request.amount,"SQLite payment must be positive");
                    Change(WarehousePay,{w,request.amount}); Change(DistrictPay,{w,d,request.amount});
                    Change(CustomerPay,{w,d,c,request.amount}); Change(HistoryInsert,{request.identity,w,d,c,request.amount}); break;
                case Kind::OrderStatus: {
                    Require(One(CustomerExists,{w,d,c})==1,"SQLite customer absent");
                    { auto q=Query(LatestOrder,{w,d,c}); if(q.Next()) out->order=q.Number(); }
                    if(!out->order) break;
                    uint64_t lines;
                    { auto q=Query(OrderDetails,{w,d,out->order}); Require(q.Next() && q.Number()==c,"SQLite order customer mismatch"); lines=q.Number(2); }
                    auto q=Query(LineSum,{w,d,out->order}); Require(q.Next() && q.Number(1)==lines,"SQLite line count mismatch"); out->amount=q.Number(); break;
                }
                case Kind::Delivery: {
                    Require(request.identity,"SQLite carrier must be positive"); One(DistrictNext,{w,d});
                    { auto q=Query(FirstQueue,{w,d}); if(q.Next())out->order=q.Number(); }
                    if(!out->order)break;
                    uint64_t customer,lines;
                    { auto q=Query(OrderDetails,{w,d,out->order}); Require(q.Next() && q.Number(1)==0,"SQLite queued order already delivered"); customer=q.Number();lines=q.Number(2); }
                    { auto q=Query(LineSum,{w,d,out->order}); Require(q.Next() && q.Number(1)==lines,"SQLite delivery line count"); out->amount=q.Number(); }
                    Change(OrderDeliver,{w,d,out->order,request.identity}); Change(LinesDeliver,{w,d,out->order,request.identity},lines);
                    Change(CustomerDeliver,{w,d,customer,out->amount}); Change(QueueDelete,{w,d,out->order}); break;
                }
                case Kind::StockLevel: {
                    const auto next=One(DistrictNext,{w,d}); out->amount=One(StockCount,{w,d,
                        next>engine_.shape_.stock_window?next-engine_.shape_.stock_window:1,next,engine_.threshold_}); break;
                }
                }
                Run(commit?Commit:Rollback); return {};
            } catch(const SQLiteError& error) {
                db_.Rollback();
                if(error.Busy())return axiom::Status::Busy(error.what());
                if((error.code&255)==SQLITE_CONSTRAINT)return axiom::Status::InvalidArgument(error.what());
                return axiom::Status::IOError(error.what());
            } catch(...) { db_.Rollback(); throw; }
        }
        r::Row Get(Table table,const r::Row& key) override {
            std::string where;
            for(size_t n=0;n<key.size();++n) { if(n)where+=" AND ";where+=engine_.schemas_[table].columns[n].name+"="+std::to_string(U(key[n])); }
            auto s=db_.Prepare("SELECT * FROM "+std::string(names[table])+" WHERE "+where); SQLiteConnection::Query q(db_.get(),s.get());
            Require(q.Next(),"SQLite required row absent"); auto row=q.Row(engine_.schemas_[table]);Require(!q.Next(),"SQLite point cardinality");return row;
        }
        std::vector<r::Row> All(Table table) override {
            Require(engine_.shape_.records<=100003,"SQLite full scans are fixture-only");
            const auto& schema=engine_.schemas_[table];
            auto scan=[&](const std::string& index) {
                auto s=db_.Prepare("SELECT * FROM "+schema.name+index+" ORDER BY "+ColumnNames(schema,schema.primary_key));
                SQLiteConnection::Query q(db_.get(),s.get());std::vector<r::Row> rows;while(q.Next())rows.push_back(q.Row(schema));return rows;
            };
            auto rows=scan("");
            for(const auto& index:schema.indexes)Require(scan(" INDEXED BY "+index.name)==rows,"SQLite secondary index differs from base rows");
            return rows;
        }
    private:
        SQLiteConnection::Query Query(Sql id,std::initializer_list<uint64_t> values={}) { return SQLiteConnection::Query(db_.get(),statements_[id].get(),values); }
        void Run(Sql id,std::initializer_list<uint64_t> values={}) { auto q=Query(id,values);Require(!q.Next(),"SQLite write returned row"); }
        void Change(Sql id,std::initializer_list<uint64_t> values,uint64_t expected=1) { Run(id,values);Require(uint64_t(sqlite3_changes64(db_.get()))==expected,"SQLite affected rows mismatch"); }
        uint64_t One(Sql id,std::initializer_list<uint64_t> values) { auto q=Query(id,values);Require(q.Next(),"SQLite scalar row absent");const auto n=q.Number();Require(!q.Next(),"SQLite scalar cardinality");return n; }
        SQLiteEngine& engine_; SQLiteConnection db_; std::array<SQLiteConnection::Statement,SqlCount> statements_;
    };
    std::unique_ptr<Session> Connect() override { return std::make_unique<Connection>(*this); }
    void Load(size_t callers) override {
        const auto cache=control_->Scalar("PRAGMA cache_size"),page=control_->Scalar("PRAGMA page_size");
        const uint64_t envelope=cache<0?uint64_t(-cache)*1024:uint64_t(cache)*page;
        Require(envelope,"SQLite native cache envelope missing");
        std::array<uint64_t,10> limits{};for(size_t t=1;t<limits.size();++t)limits[t]=std::max<uint64_t>(1,envelope/LogicalLoadBytes(shape_,Table(t),true));
        const auto D=shape_.districts,C=shape_.customers,I=shape_.items,O=shape_.initial_orders,L=shape_.lines;
        auto div=[](uint64_t n){return "(seq/"+std::to_string(n)+")";};
        auto mod=[](const std::string& s,uint64_t n){return "("+s+"%"+std::to_string(n)+")";};
        std::array<std::string,10> fields;
        fields[Warehouse]="seq+1,0";fields[District]=div(D)+"+1,"+mod("seq",D)+"+1,"+std::to_string(O+1)+",0";
        fields[Customer]=div(D*C)+"+1,"+mod(div(C),D)+"+1,"+mod("seq",C)+"+1,0,0,0";
        fields[Item]="seq+1,100+(seq+1)%10000";fields[Stock]=div(I)+"+1,"+mod("seq",I)+"+1,100,0,0";
        const auto order=div(D*O)+"+1,"+mod(div(O),D)+"+1,"+mod("seq",O)+"+1";
        fields[Order]=order+","+mod(mod("seq",O),C)+"+1,0,"+std::to_string(L);fields[NewOrder]=order;
        const auto item="1+"+mod(mod("seq",O*L),I);
        fields[OrderLine]=div(D*O*L)+"+1,"+mod(div(O*L),D)+"+1,"+mod(div(L),O)+"+1,"+mod("seq",L)+"+1,"+item+",5,5*(100+("+item+")%10000),0,0";
        std::array<std::string,10> insert;
        for(size_t t=1;t<9;++t) {
            if(t!=NewOrder)fields[t]+=",zeroblob("+std::to_string(shape_.value_bytes-1-value_fields[t]*8)+")";
            insert[t]="WITH RECURSIVE numbers(seq) AS (SELECT ?1 UNION ALL SELECT seq+1 FROM numbers WHERE seq+1<?2) INSERT INTO "+std::string(names[t])+" SELECT "+fields[t]+" FROM numbers";
        }
        Emit({{"event","load-plan"},{"logical_bytes_per_transaction",envelope},{"byte_reference","effective per-connection SQLite native cache allowance"},
            {"writer_admission","native BEGIN IMMEDIATE/busy handler; no harness writer mutex"}});
        std::atomic<uint64_t> admission_timeouts{0};
        ForeignKeyLoad(shape_,callers,limits,[&](size_t) {
            struct Worker {
                SQLiteConnection db;std::array<SQLiteConnection::Statement,10> insert;SQLiteConnection::Statement begin,commit;
                Worker(const std::string& path,const Json& profile,const std::array<std::string,10>& sql,SQLiteCheckpointStats* stats):db(path,profile,false,stats),begin(db.Prepare("BEGIN IMMEDIATE")),commit(db.Prepare("COMMIT")) {
                    for(size_t t=1;t<9;++t)insert[t]=db.Prepare(sql[t]);
                }
            };
            auto worker=std::make_shared<Worker>(path_,profile_,insert,&checkpoint_stats_);
            return [&,worker](Table table,uint64_t first,uint64_t end) {
                // Retry only admission, before any row is written. Mixed
                // attempts are never retried or hidden from conflict counts.
                for(;;) {
                    try { SQLiteConnection::Query q(worker->db.get(),worker->begin.get());Require(!q.Next(),"SQLite load begin");break; }
                    catch(const SQLiteError& e) { if(!e.Busy())throw;++admission_timeouts; }
                }
                try {
                    { SQLiteConnection::Query q(worker->db.get(),worker->insert[table].get(),{first,end});Require(!q.Next(),"SQLite load insert"); }
                    Require(uint64_t(sqlite3_changes64(worker->db.get()))==end-first,"SQLite load count");
                    SQLiteConnection::Query q(worker->db.get(),worker->commit.get());Require(!q.Next(),"SQLite load commit");
                } catch(...) { worker->db.Rollback();throw; }
            };
        });
        Emit({{"event","load-admission"},{"busy_timeout_retries",admission_timeouts.load()}});
    }
    void Flush() override {
        control_->Exec("PRAGMA optimize");int log=0,done=0;
        if(sqlite3_wal_checkpoint_v2(control_->get(),"main",SQLITE_CHECKPOINT_TRUNCATE,&log,&done)!=SQLITE_OK)throw SQLiteError(control_->get());
    }
    Json Resources() override {
        Json options=Json::array();for(int n=0;const auto* option=sqlite3_compileoption_get(n);++n)options.push_back(option);
        return {{"version",sqlite3_libversion()},{"source_id",sqlite3_sourceid()},{"compile_options",options},
            {"profile",profile_},{"page_count",control_->Scalar("PRAGMA page_count")},{"freelist_count",control_->Scalar("PRAGMA freelist_count")},
            {"checkpoint_attempts",checkpoint_stats_.attempts.load()},
            {"checkpoint_completed",checkpoint_stats_.completed.load()},
            {"checkpoint_busy",checkpoint_stats_.busy.load()},
            {"checkpoint_errors",checkpoint_stats_.errors.load()},
            {"checkpoint_last_error",checkpoint_stats_.last_error.load()},
            {"checkpoint_maximum_frames",checkpoint_stats_.maximum_frames.load()}};
    }
    void Close() override { control_.reset(); }
private:
    std::string ShapeValues() const {
        std::string out;for(const auto n:{shape_.warehouses,shape_.districts,shape_.customers,shape_.items,shape_.initial_orders,
            shape_.lines,shape_.stock_window,threshold_,uint64_t(shape_.value_bytes)}) { if(!out.empty())out+=',';out+=std::to_string(n); }return out;
    }
    std::map<std::string,std::string> Ddl() const {
        std::map<std::string,std::string> result;
        for(size_t t=1;t<schemas_.size();++t) {
            const auto& s=schemas_[t];std::string ddl="CREATE TABLE "+s.name+"(";
            for(size_t c=0;c<s.columns.size();++c) { if(c)ddl+=',';ddl+=s.columns[c].name+(s.columns[c].type==r::Type::kBytes?" BLOB NOT NULL":" INTEGER NOT NULL"); }
            ddl+=",PRIMARY KEY("+ColumnNames(s,s.primary_key)+")";
            for(const auto& fk:s.foreign_keys)ddl+=",CONSTRAINT "+fk.name+" FOREIGN KEY("+ColumnNames(s,fk.columns)+") REFERENCES "+schemas_[fk.referenced_table].name+
                "("+ColumnNames(schemas_[fk.referenced_table],fk.referenced_columns)+") ON UPDATE RESTRICT ON DELETE RESTRICT";
            ddl+=") STRICT";if(s.primary_key.size()>1)ddl+=", WITHOUT ROWID";result.emplace(s.name,std::move(ddl));
            for(const auto& index:s.indexes)result.emplace(index.name,"CREATE INDEX "+index.name+" ON "+s.name+"("+ColumnNames(s,PhysicalIndexColumns(s,index))+")");
        }
        result.emplace("bench_shape","CREATE TABLE bench_shape(w INTEGER,d INTEGER,c INTEGER,i INTEGER,o INTEGER,l INTEGER,window INTEGER,threshold INTEGER,value_bytes INTEGER) STRICT");
        return result;
    }
    std::string path_;Shape shape_;uint64_t threshold_;Json profile_;std::array<r::Schema,10> schemas_;
    SQLiteCheckpointStats checkpoint_stats_;
    std::unique_ptr<SQLiteConnection> control_;std::array<std::string,SqlCount> sql_;
};
} // namespace relational_comparison
