#pragma once
#include "order_engines.h"
#include <mysql.h>

namespace relational_comparison {
class MySqlError : public std::runtime_error {
public:
    MySqlError(unsigned code, const char* state, const char* message)
        : std::runtime_error(std::string("MariaDB ")+std::to_string(code)+" ["+state+"]: "+message), code(code), state(state) {}
    bool Conflict() const { return code==1205 || code==1213 || state=="40001"; }
    unsigned code;
    std::string state;
};
class MyConnection {
public:
    using Result=std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)>;
    explicit MyConnection(const std::string& socket, const char* database="orders_bench", bool innodb=false) {
        // Library lifetime encloses every connection and worker; per-thread
        // state is released when that worker exits, including exception paths.
        struct Library { Library(){Require(mysql_library_init(0,nullptr,nullptr)==0,"MariaDB library init");}
            ~Library(){mysql_library_end();} };
        static Library library;
        struct Thread { Thread(){Require(mysql_thread_init()==0,"MariaDB thread init");} ~Thread(){mysql_thread_end();} };
        thread_local Thread thread;
        MYSQL* raw=mysql_init(nullptr); Require(raw!=nullptr,"MariaDB connection allocation");
        db_.reset(raw);
        if(!mysql_real_connect(raw,nullptr,"root",nullptr,database,0,socket.c_str(),CLIENT_MULTI_RESULTS)) Fail();
        Exec("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        if(innodb) {
            auto result=Exec("SELECT @@innodb_flush_log_at_trx_commit,@@unique_checks,"
                "@@innodb_doublewrite IN ('ON','1'),@@innodb_checksum_algorithm<>'none',"
                "@@innodb_force_recovery,@@innodb_read_only,@@tx_isolation");
            const auto row=mysql_fetch_row(result.get());
            Require(row && std::string(row[0])=="1" && std::string(row[1])=="1" &&
                std::string(row[2])=="1" && std::string(row[3])=="1" && std::string(row[4])=="0" &&
                std::string(row[5])=="0" && std::string(row[6])=="REPEATABLE-READ",
                "InnoDB durability/constraint/isolation drift");
        } else {
            auto result=Exec("SELECT @@rocksdb_flush_log_at_trx_commit,@@rocksdb_write_disable_wal,"
                "@@unique_checks,@@rocksdb_bulk_load,@@tx_isolation");
            const auto row=mysql_fetch_row(result.get());
            Require(row && std::string(row[0])=="1" && std::string(row[1])=="0" && std::string(row[2])=="1" &&
                std::string(row[3])=="0" && std::string(row[4])=="REPEATABLE-READ","MyRocks durability/constraint/isolation drift");
        }
    }
    MYSQL* get() { return db_.get(); }
    [[noreturn]] void Fail() { throw MySqlError(mysql_errno(get()),mysql_sqlstate(get()),mysql_error(get())); }
    Result Exec(const std::string& sql) {
        if(mysql_real_query(get(),sql.data(),sql.size())) Fail();
        Result result(mysql_store_result(get()),mysql_free_result);
        if(!result && mysql_field_count(get())) Fail();
        return result;
    }
private:
    std::unique_ptr<MYSQL,decltype(&mysql_close)> db_{nullptr,mysql_close};
};

class MyRocksEngine final : public Engine {
public:
    MyRocksEngine(const std::string& socket,const Shape& shape,uint64_t threshold,
                  const std::string& schema_path,bool fresh,bool innodb=false,uint64_t load_buffer_bytes=0,bool foreign_keys=false,bool extra_indexes=false)
        : socket_(socket),shape_(shape),innodb_(innodb),foreign_keys_(foreign_keys),expanded_indexes_(foreign_keys || extra_indexes),
          load_buffer_bytes_(load_buffer_bytes),control_(socket,"orders_bench",innodb) {
        Require(!foreign_keys_ || innodb_, "MyRocks cannot run the enforced-FK arm");
        Require(!extra_indexes || (!innodb_ && !foreign_keys_), "Index-only mode is a MyRocks comparator");
        if(fresh) {
            std::ifstream input(schema_path); Require(bool(input),"MyRocks schema file unavailable");
            std::string sql(std::istreambuf_iterator<char>(input),{});
            if(foreign_keys_) ParentFirstNewOrder(&sql, false);
            if(innodb_) {
                const std::string from="ENGINE=ROCKSDB",to="ENGINE=InnoDB";
                size_t at=0,count=0;
                while((at=sql.find(from,at))!=std::string::npos){sql.replace(at,from.size(),to);at+=to.size();++count;}
                Require(count==10,"InnoDB schema must reuse exactly ten original table definitions");
            }
            const std::string token="$LINES$", marker="\n-- statement\n";
            size_t pos=0;
            while((pos=sql.find(token,pos))!=std::string::npos) sql.replace(pos,token.size(),std::to_string(shape.lines));
            size_t start=0;
            while((pos=sql.find(marker,start))!=std::string::npos) {control_.Exec(sql.substr(start,pos-start));start=pos+marker.size();}
            control_.Exec(sql.substr(start));
            if(expanded_indexes_) for(const auto& statement:ForeignKeyDdl(foreign_keys_)) control_.Exec(statement);
            std::string values;
            for(const auto n:{shape.warehouses,shape.districts,shape.customers,shape.items,shape.initial_orders,
                shape.lines,shape.stock_window,threshold,uint64_t(shape.value_bytes)}) {
                if(!values.empty())values+=',';values+=std::to_string(n);
            }
            control_.Exec("INSERT INTO bench_shape VALUES("+values+")");
        }
        auto tables=control_.Exec("SELECT TABLE_NAME,ENGINE FROM information_schema.TABLES WHERE TABLE_SCHEMA='orders_bench'");
        Require(mysql_num_rows(tables.get())==10,"MyRocks table count mismatch");
        while(auto row=mysql_fetch_row(tables.get())) Require(std::string(row[1])==(innodb_?"InnoDB":"ROCKSDB"),"application table storage engine drift");
        VerifySchema();
    }
    class Connection final : public Session {
    public:
        explicit Connection(MyRocksEngine& engine):engine_(engine),db_(engine.socket_,"orders_bench",engine.innodb_) {
            const std::array<const char*,5> names{"new_order","payment","order_status","delivery","stock_level"};
            for(size_t n=0;n<names.size();++n) {
                auto& stmt=statements_[n];stmt.reset(mysql_stmt_init(db_.get()));Require(bool(stmt),"MyRocks statement allocation");
                const auto query=std::string("CALL bench_")+names[n]+"(?,?,?,?,?,?)";
                if(mysql_stmt_prepare(stmt.get(),query.data(),query.size())) Fail(stmt.get());
            }
        }
        axiom::Status Execute(const Request& request,Outcome* out,bool commit) override {
            auto* stmt=statements_[static_cast<size_t>(request.kind)].get();
            try {
                uint64_t parameters[]{request.warehouse,request.district,request.customer,request.amount,request.identity,uint64_t(commit)};
                std::array<MYSQL_BIND,6> binds{};
                for(size_t n=0;n<binds.size();++n) {binds[n].buffer_type=MYSQL_TYPE_LONGLONG;binds[n].buffer=&parameters[n];binds[n].is_unsigned=true;}
                if(mysql_stmt_bind_param(stmt,binds.data()) || mysql_stmt_execute(stmt)) Fail(stmt);
                size_t result_rows=0;
                // CALL also returns a trailing OK packet. Consume all results
                // before reusing the connection; SQL emits rows only AFTER the
                // transaction commits/rolls back, never before a commit error.
                do {
                    if(mysql_stmt_field_count(stmt)) {
                        Require(mysql_stmt_field_count(stmt)==2,"MyRocks business result shape");
                        uint64_t values[2]{};my_bool nulls[2]{},errors[2]{};std::array<MYSQL_BIND,2> outputs{};
                        for(size_t n=0;n<2;++n) {outputs[n].buffer_type=MYSQL_TYPE_LONGLONG;outputs[n].buffer=&values[n];
                            outputs[n].is_unsigned=true;outputs[n].is_null=&nulls[n];outputs[n].error=&errors[n];}
                        if(mysql_stmt_bind_result(stmt,outputs.data())) Fail(stmt);
                        int status;
                        while((status=mysql_stmt_fetch(stmt))!=MYSQL_NO_DATA) {
                            if(status!=0) Fail(stmt);
                            Require(!nulls[0] && !nulls[1] && !errors[0] && !errors[1],"MyRocks business result conversion");
                            out->order=values[0];out->amount=values[1];++result_rows;
                        }
                    }
                    mysql_stmt_free_result(stmt);
                    const auto next=mysql_stmt_next_result(stmt);
                    if(next==-1)break;
                    if(next>0)Fail(stmt);
                }while(true);
                Require(result_rows==1,"MyRocks business result cardinality");return {};
            }catch(const MySqlError& error) {
                mysql_stmt_free_result(stmt);
                while(mysql_stmt_next_result(stmt)==0)mysql_stmt_free_result(stmt);
                // MariaDB 11.8 snapshot isolation reports ER_CHECKREAD (1020)
                // for a changed row. Every procedure has already rolled back
                // through its SQLEXCEPTION handler; count the aborted attempt.
                if(error.Conflict() || (engine_.innodb_ && error.code==1020))
                    return axiom::Status::Busy(error.what());
                return axiom::Status::IOError(error.what());
            }
        }
        r::Row Get(Table table,const r::Row& key) override {
            const auto schema=Schemas()[table];std::string where;
            for(size_t n=0;n<key.size();++n) {if(n)where+=" AND ";where+=schema.columns[n].name+"="+std::to_string(U(key[n]));}
            auto result=db_.Exec("SELECT * FROM "+std::string(names[table])+" WHERE "+where);
            Require(mysql_num_rows(result.get())==1,"MyRocks required row missing");return Decode(table,result.get());
        }
        std::vector<r::Row> All(Table table) override {
            Require(engine_.shape_.records<=100003,"full comparison scans are fixture-only");std::string order;
            for(unsigned n=0;n<primary_fields[table];++n){if(n)order+=',';order+=std::to_string(n+1);}
            auto result=db_.Exec("SELECT * FROM "+std::string(names[table])+" ORDER BY "+order);
            std::vector<r::Row> rows;const auto count=mysql_num_rows(result.get());
            for(uint64_t n=0;n<count;++n)rows.push_back(Decode(table,result.get()));return rows;
        }
        IndexProbe ProbeIndex(const IndexBuild& spec,uint64_t value,uint64_t max_order) override {
            auto result=db_.Exec("SELECT COUNT(*),COALESCE(SUM(o<="+std::to_string(max_order)+"),0) FROM order_lines FORCE INDEX("+
                spec.name+") WHERE "+spec.columns.at(0)+"="+std::to_string(value));
            const auto row=mysql_fetch_row(result.get());Require(row && row[0] && row[1],"MariaDB index probe result missing");
            return {std::stoull(row[0]),std::stoull(row[1])};
        }
    private:
        [[noreturn]] static void Fail(MYSQL_STMT* stmt) {throw MySqlError(mysql_stmt_errno(stmt),mysql_stmt_sqlstate(stmt),mysql_stmt_error(stmt));}
        r::Row Decode(Table table,MYSQL_RES* result) {
            const auto schema=Schemas()[table];r::Row out;
            Require(mysql_num_fields(result)==schema.columns.size(),"MyRocks typed row shape mismatch");
            const auto row=mysql_fetch_row(result);const auto lengths=mysql_fetch_lengths(result);
            Require(row && lengths,"MyRocks row missing");
            for(size_t c=0;c<schema.columns.size();++c) {
                Require(row[c]!=nullptr,"unexpected MyRocks NULL");
                if(schema.columns[c].type==r::Type::kInt64)out.emplace_back(int64_t(std::stoll(row[c])));
                else if(schema.columns[c].type==r::Type::kUint64)out.emplace_back(uint64_t(std::stoull(row[c])));
                else out.emplace_back(std::string(row[c],lengths[c]));
            }
            return out;
        }
        struct StatementDelete {void operator()(MYSQL_STMT* stmt)const{mysql_stmt_close(stmt);}};
        MyRocksEngine& engine_;
        MyConnection db_;
        std::array<std::unique_ptr<MYSQL_STMT,StatementDelete>,5> statements_;
    };
    std::unique_ptr<Session> Connect() override{return std::make_unique<Connection>(*this);}
    void Load(size_t callers) override {
        uint64_t buffer_bytes=load_buffer_bytes_,lock_limit=UINT64_MAX;
        if(!innodb_) {
            auto options=control_.Exec("SELECT VALUE FROM information_schema.ROCKSDB_CF_OPTIONS WHERE CF_NAME='default' AND OPTION_TYPE='WRITE_BUFFER_SIZE'");
            Require(mysql_num_rows(options.get())==1,"MyRocks write buffer default missing");
            buffer_bytes=std::stoull(mysql_fetch_row(options.get())[0]);
            auto locks=control_.Exec("SELECT @@rocksdb_max_row_locks");lock_limit=std::stoull(mysql_fetch_row(locks.get())[0]);
        }
        const auto envelope=buffer_bytes/callers;
        Require(envelope && lock_limit,"invalid MariaDB load limits");
        const auto W=shape_.warehouses,D=shape_.districts,C=shape_.customers,I=shape_.items,O=shape_.initial_orders,L=shape_.lines;
        const std::array<uint64_t,10> counts{0,W,W*D,W*D*C,I,W*I,W*D*O,W*D*O*L,W*D*O,0};
        auto div=[](uint64_t n){return "(seq DIV "+std::to_string(n)+")";};
        auto mod=[](const std::string& s,uint64_t n){return "("+s+"%"+std::to_string(n)+")";};
        std::array<std::string,10> fields;
        fields[Warehouse]="seq+1,0";
        fields[District]=div(D)+"+1,"+mod("seq",D)+"+1,"+std::to_string(O+1)+",0";
        fields[Customer]=div(D*C)+"+1,"+mod(div(C),D)+"+1,"+mod("seq",C)+"+1,0,0,0";
        fields[Item]="seq+1,100+(seq+1)%10000";
        fields[Stock]=div(I)+"+1,"+mod("seq",I)+"+1,100,0,0";
        const auto order=div(D*O)+"+1,"+mod(div(O),D)+"+1,"+mod("seq",O)+"+1";
        fields[Order]=order+","+mod(mod("seq",O),C)+"+1,0,"+std::to_string(L);fields[NewOrder]=order;
        const auto item="1+"+mod(mod("seq",O*L),I);
        fields[OrderLine]=div(D*O*L)+"+1,"+mod(div(O*L),D)+"+1,"+mod(div(L),O)+"+1,"+mod("seq",L)+"+1,"+
            item+",5,5*(100+("+item+")%10000),0,0";
        Json batches=Json::object();std::array<uint64_t,10> batch{};
        for(size_t t=1;t<9;++t) {
            // Bound logical row+index bytes per transaction by an equal share
            // of the actual default memtable. This is not an RSS cap: native
            // lock/write-batch overhead and cache are measured at group level.
            const auto bytes=LogicalLoadBytes(shape_,Table(t),expanded_indexes_);
            batch[t]=std::min<uint64_t>(envelope/bytes,lock_limit/EntriesPerRow(Table(t),expanded_indexes_));Require(batch[t]>0,"load row exceeds envelope");
            batches[names[t]]={{"rows",batch[t]},{"logical_bytes_per_row",bytes}};
            if(t!=NewOrder)fields[t]+=",UNHEX(REPEAT('00',"+std::to_string(shape_.value_bytes-1-value_fields[t]*8)+"))";
        }
        Emit({{"event","load-plan"},{"logical_bytes_per_transaction",envelope},{"max_row_locks",lock_limit},{"batches",batches}});
        if(foreign_keys_) {
            // History has no initial rows, but the scheduler validates all
            // table capacities without inventing a separate resource budget.
            batch[History]=std::max<uint64_t>(1,envelope/LogicalLoadBytes(shape_,History,true));
            ForeignKeyLoad(shape_,callers,batch,[&](size_t) {
                auto db=std::make_shared<MyConnection>(socket_,"orders_bench",true);
                auto checks=db->Exec("SELECT @@foreign_key_checks");
                Require(std::string(mysql_fetch_row(checks.get())[0])=="1","InnoDB FK checks disabled");
                return [&,db](Table table,uint64_t first,uint64_t end) {
                    db->Exec("INSERT INTO "+std::string(names[table])+" SELECT "+fields[table]+" FROM seq_"+
                        std::to_string(first)+"_to_"+std::to_string(end-1));
                    Require(mysql_affected_rows(db->get())==end-first,"InnoDB FK chunk count");
                };
            });
            return;
        }
        std::array<std::unique_ptr<LoadWorkQueue>,10> queues;
        Json chunks=Json::object();
        for(size_t t=1;t<9;++t) {
            queues[t]=std::make_unique<LoadWorkQueue>(counts[t],callers,batch[t]);
            chunks[names[t]]=std::min(queues[t]->chunk(),batch[t]);
        }
        Emit({{"event","load-scheduling"},{"policy","shared-chunks-v2"},{"chunk_rows",chunks}});
        std::atomic<uint64_t> completed{0},rows{0};std::atomic<bool> cancel{false};std::vector<std::future<void>> jobs;const auto begin=Ns();
        for(size_t c=0;c<callers;++c)jobs.push_back(std::async(std::launch::async,[&,c]{
            try {
                MyConnection db(socket_,"orders_bench",innodb_);
                for(const auto t:{Item,Warehouse,Stock,District,Customer,Order,NewOrder,OrderLine}) {
                    uint64_t start,end;
                    while(!cancel.load(std::memory_order_relaxed) && queues[t]->Claim(start,end,batch[t])) {
                        const auto n=end-start;
                        db.Exec("INSERT INTO "+std::string(names[t])+" SELECT "+fields[t]+" FROM seq_"+std::to_string(start)+"_to_"+std::to_string(start+n-1));
                        Require(mysql_affected_rows(db.get())==n,"MyRocks load row count mismatch");
                        completed.fetch_add(n*EntriesPerRow(t,expanded_indexes_),std::memory_order_relaxed);
                        rows.fetch_add(n,std::memory_order_relaxed);
                    }
                }
            }catch(...){cancel.store(true);throw;}
        }));
        std::exception_ptr error;
        for(auto& job:jobs) {
            while(job.wait_for(std::chrono::seconds(5))!=std::future_status::ready)
                Emit({{"event","progress"},{"phase","load"},{"completed",completed.load()},{"rows",rows.load()},{"seconds",(Ns()-begin)/1e9}});
            try{job.get();}catch(...){if(!error)error=std::current_exception();}
        }
        if(error)std::rethrow_exception(error);const auto count=completed.load();
        Require(count==InitialEntries(shape_,expanded_indexes_),"MyRocks initial entry count mismatch");
        const auto seconds=(Ns()-begin)/1e9;
        Emit({{"event","phase"},{"phase","load"},{"seconds",seconds},{"records",count},{"entries_s",count/seconds},{"callers",callers},
            {"rows",rows.load()},{"index_entries",count-rows.load()},{"rows_s",rows.load()/seconds},
            {"load_scheduling","shared-chunks-v2"},
            {"load_method","native INSERT SELECT, shared disjoint chunks, bounded transactions, automatic indexes, synchronous WAL"}});
    }
    void BuildIndex(const IndexBuild& spec,const std::function<void(uint64_t)>&) override {
        // Own connection: the build may run while Mixed uses control_ for Resources().
        MyConnection db(socket_,"orders_bench",innodb_);
        db.Exec("ALTER TABLE order_lines ADD INDEX "+spec.name+"("+IndexColumns(spec)+"), ALGORITHM=INPLACE, LOCK="+IndexLock());
    }
    void DropIndex(const IndexBuild& spec) override {
        control_.Exec("ALTER TABLE order_lines DROP INDEX "+spec.name+", ALGORITHM=INPLACE, LOCK="+IndexLock());
    }
    // MyRocks rejects LOCK=NONE for ADD INDEX (MariaDB 1845); SHARED is its
    // strongest supported mode and blocks writes until the build finishes.
    std::string IndexLock() const { return innodb_?"NONE":"SHARED"; }
    std::string IndexBuildMethod() const override {
        return "ALTER TABLE ADD INDEX, ALGORITHM=INPLACE, LOCK="+IndexLock()+(innodb_?"; writes continue":"; writes block (LOCK=NONE unsupported)");
    }
    std::pair<uint64_t,uint64_t> CountIndexAndTable(const IndexBuild& spec) override {
        auto count=[&](const std::string& index) {
            auto result=control_.Exec("SELECT COUNT(*) FROM order_lines FORCE INDEX("+index+")");
            const auto row=mysql_fetch_row(result.get());Require(row && row[0],"MariaDB count missing");return std::stoull(row[0]);
        };
        return {count(spec.name),count("PRIMARY")};
    }
    void Flush() override {
        if(innodb_) {
            std::string tables;
            for(size_t t=1;t<10;++t){if(t>1)tables+=',';tables+=names[t];}
            // Export flushes dirty table pages without changing the running
            // flushing policy. The loader is joined; no foreground work races.
            control_.Exec("FLUSH TABLES "+tables+" FOR EXPORT");
            control_.Exec("UNLOCK TABLES");
        } else control_.Exec("SET GLOBAL rocksdb_force_flush_memtable_now=1");
        for(size_t t=1;t<10;++t)control_.Exec("ANALYZE TABLE "+std::string(names[t]));
    }
    Json Resources() override {
        Json result;auto variables=control_.Exec("SHOW GLOBAL VARIABLES");
        while(auto row=mysql_fetch_row(variables.get())) if(std::string(row[0]).rfind(innodb_?"innodb_":"rocksdb_",0)==0 || std::string(row[0])=="version")result["variables"][row[0]]=row[1];
        auto status=control_.Exec(innodb_?"SHOW GLOBAL STATUS LIKE 'Innodb%'":"SHOW GLOBAL STATUS LIKE 'Rocksdb%'");
        while(auto row=mysql_fetch_row(status.get()))result["status"][row[0]]=row[1];
        return result;
    }
    void Close() override {} // controller owns real server shutdown/restart
private:
    void VerifySchema() {
        auto constraints=control_.Exec(
            "SELECT CONCAT(k.CONSTRAINT_NAME,':',k.TABLE_NAME,':',GROUP_CONCAT(k.COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ','),':',"
            "k.REFERENCED_TABLE_NAME,':',GROUP_CONCAT(k.REFERENCED_COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ',')),"
            "r.UPDATE_RULE='RESTRICT' AND r.DELETE_RULE='RESTRICT' "
            "FROM information_schema.KEY_COLUMN_USAGE k JOIN information_schema.REFERENTIAL_CONSTRAINTS r "
            "ON r.CONSTRAINT_SCHEMA=k.CONSTRAINT_SCHEMA AND r.CONSTRAINT_NAME=k.CONSTRAINT_NAME AND r.TABLE_NAME=k.TABLE_NAME "
            "WHERE k.TABLE_SCHEMA='orders_bench' AND k.REFERENCED_TABLE_NAME IS NOT NULL "
            "GROUP BY k.CONSTRAINT_NAME,k.TABLE_NAME,k.REFERENCED_TABLE_NAME,r.UPDATE_RULE,r.DELETE_RULE");
        std::set<std::string> actual;
        while(auto row=mysql_fetch_row(constraints.get())) {
            Require(std::string(row[1])=="1","MariaDB FK mode drift"); actual.insert(row[0]);
        }
        Require(actual==ForeignKeyCatalogRows(foreign_keys_),"MariaDB FK schema drift");
        auto indexes=control_.Exec(
            "SELECT CONCAT(INDEX_NAME,':',TABLE_NAME,':',GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR ',')),"
            "MIN(NON_UNIQUE)=1 AND COUNT(SUB_PART)=0 "
            "FROM information_schema.STATISTICS WHERE TABLE_SCHEMA='orders_bench' AND INDEX_NAME<>'PRIMARY' GROUP BY INDEX_NAME,TABLE_NAME");
        actual.clear();
        while(auto row=mysql_fetch_row(indexes.get())) {
            Require(std::string(row[1])=="1","MariaDB index mode drift"); actual.insert(row[0]);
        }
        Require(IndexRowsMatch(actual,IndexCatalogRows(expanded_indexes_)),"MariaDB index schema drift");
        auto checks=control_.Exec("SELECT @@foreign_key_checks");
        Require(std::string(mysql_fetch_row(checks.get())[0])=="1","MariaDB FK checks disabled");
    }
    std::string socket_;
    Shape shape_;
    bool innodb_;
    const bool foreign_keys_;
    const bool expanded_indexes_;
    uint64_t load_buffer_bytes_;
    MyConnection control_;
};
} // namespace relational_comparison
