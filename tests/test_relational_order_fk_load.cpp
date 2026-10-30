// Bounded correctness fixture, not a performance/resource profile.
#include "../bench/relational/order_fk_load.h"
#include "../bench/relational/order_fk_schema.h"

int main() {
    namespace c = relational_comparison;
    try {
        c::Shape shape{3,2,5,13,7,4,3,128}; shape.Validate();
        std::array<std::vector<c::r::Row>,10> original;
        for (uint64_t n=0;n<shape.records;++n) {
            const auto row=c::Initial(shape,n); if(row.entries) original[row.table].push_back(row.row);
        }
        const auto counts=c::InitialCounts(shape); uint64_t rows=0,entries=0;
        for(size_t t=1;t<counts.size();++t) {
            Require(original[t].size()==counts[t],"table-local row count"); rows+=counts[t];
            for(uint64_t n=0;n<counts[t];++n) {
                const auto row=c::InitialInTable(shape,c::Table(t),n);
                Require(row.table==t && row.row==original[t][n],"table-local generator changed a row");
                entries+=c::EntriesPerRow(c::Table(t),true);
            }
        }
        Require(c::InitialEntries(shape,false)==shape.records,"baseline entry count");
        Require(entries==c::InitialEntries(shape,true),"FK entry count");
        Require(entries==shape.records+counts[c::Stock]+counts[c::OrderLine],"added indexes not accounted");
        Require(c::ForeignKeyCatalogRows(true).size()==9 && c::IndexCatalogRows(true).size()==4,"FK schema count");
        // The ablation retains every index definition but has no FK metadata;
        // it must not silently fall back to the one-index baseline schema.
        const auto enforced=c::Schemas(true), index_only=c::Schemas(false,true);
        for(size_t t=1;t<index_only.size();++t) {
            Require(index_only[t].foreign_keys.empty(),"index-only schema retained an FK");
            Require(index_only[t].indexes.size()==enforced[t].indexes.size(),"index-only schema lost an index");
            for(size_t i=0;i<index_only[t].indexes.size();++i)
                Require(index_only[t].indexes[i].name==enforced[t].indexes[i].name &&
                    index_only[t].indexes[i].columns==enforced[t].indexes[i].columns,"index-only definition drift");
        }

        std::array<uint64_t,10> limits{}; limits.fill(2); // deliberately tiny correctness chunks
        c::ForeignKeyLoadQueue queue(shape,4,limits);
        std::array<std::vector<bool>,10> seen;
        for(size_t t=1;t<seen.size();++t) seen[t].resize(counts[t]);
        uint64_t visited=0;bool chunked=false;
        const auto record=[&](const c::ForeignKeyLoadQueue::Chunk& chunk) {
            Require(chunk.end>chunk.first && chunk.end-chunk.first<=2,"claim envelope");
            chunked|=chunk.end-chunk.first>1;
            for(auto n=chunk.first;n<chunk.end;++n) {
                Require(!seen[chunk.table][n],"duplicate chunk claim");seen[chunk.table][n]=true;++visited;
            }
        };
        std::vector<c::ForeignKeyLoadQueue::Chunk> items,warehouses;
        size_t next=1;c::ForeignKeyLoadQueue::Chunk chunk;
        while(queue.Claim(next,&chunk)) {
            record(chunk);
            Require(chunk.table==c::Item || chunk.table==c::Warehouse,"uncommitted parent unlocked child");
            (chunk.table==c::Item?items:warehouses).push_back(chunk);
        }
        Require(!items.empty() && !warehouses.empty() && !queue.Done(),"initial parent claims");
        for(const auto& parent:warehouses) queue.Committed(parent);
        bool customer_progress=false,order_progress=false;
        while(queue.Claim(next,&chunk)) {
            record(chunk);
            Require(chunk.table!=c::Stock && chunk.table!=c::OrderLine,"held item parent unlocked descendants");
            customer_progress|=chunk.table==c::Customer;order_progress|=chunk.table==c::Order;
            queue.Committed(chunk);
        }
        Require(customer_progress && order_progress,"independent customers/orders stalled behind held items");
        Require(!queue.Done(),"held item parent incorrectly complete");
        for(const auto& parent:items) queue.Committed(parent);
        while(queue.Claim(next,&chunk)) {record(chunk);queue.Committed(chunk);}
        Require(queue.Done() && visited==rows && chunked,"dependency load lost work or degraded to single-row claims");

        // Callback failure must cancel every waiter, including workers whose
        // parents can no longer be completed; no hanging fixture/service.
        bool failed=false;
        try {
            c::ForeignKeyLoad(shape,4,limits,[](size_t) {
                return [](c::Table,uint64_t,uint64_t) {throw std::runtime_error("held callback failure");};
            });
        } catch(const std::runtime_error& error) {failed=std::string(error.what())=="held callback failure";}
        Require(failed,"load failure was swallowed");
        std::cout<<"FK order load invariants PASS\n";return 0;
    } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
}
