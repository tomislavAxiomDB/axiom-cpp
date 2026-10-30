// Fixture-only, dynamic native API/allocation accounting for the sealed
// implementation selected by the runner. This is not a throughput benchmark.
// Compile with the matching sealed relational.cpp/relational_codec.cpp and
// native core. Extract linker flags with:
//   sed -n 's@^// AXIOM_WRAP_SYMBOL @-Wl,--wrap=@p' api_cost_diagnostic.cpp
// All wrapper symbols below must be linked; overload recursion is counted once.
#ifndef AXIOM_SEALED_ORDER_COMPARISON
#define AXIOM_SEALED_ORDER_COMPARISON "/mnt/ebs-archive/axiom-relational-layer.20261027/source/bench/relational/order_comparison.cpp"
#endif
#define main axiom_cost_sealed_driver_main
#include AXIOM_SEALED_ORDER_COMPARISON
#undef main

#include <cstdlib>
#include <new>

namespace api_cost {
enum Field : size_t {
    Operations, GetCalls, UpdateGetCalls, MultiGetCalls, UpdateMultiGetCalls,
    ReadKeys, ReadKeyBytes, Found, Missing, ReadErrors, ReadValueBytes,
    PutCalls, DeleteCalls, DirectPutCalls, WriteKeyBytes, WriteValueBytes,
    WriteErrors, Iterators, Allocations, AllocationBytes, InsertCalls, DependencyCalls, Fields
};
constexpr const char* field_names[] = {
    "operations", "get_calls", "get_for_update_calls", "multiget_calls", "multiget_for_update_calls",
    "point_read_keys", "point_read_user_key_bytes", "point_found", "point_missing", "point_errors", "point_returned_value_bytes",
    "transaction_put_calls", "transaction_delete_calls", "direct_db_put_calls", "write_user_key_bytes", "write_value_bytes",
    "write_errors", "iterator_creations", "caller_allocations", "caller_allocation_requested_bytes",
    "strict_insert_calls", "tracking_only_calls"
};
struct Counters {
    std::atomic<uint64_t> values[Fields]{};
    void Add(Field field, uint64_t value = 1) { values[field].fetch_add(value, std::memory_order_relaxed); }
    uint64_t Get(Field field) const { return values[field].load(std::memory_order_relaxed); }
    Json Report(bool allocation_scope) const {
        Json result = Json::object();
        for (size_t n = 0; n < Fields; ++n) result[field_names[n]] = values[n].load(std::memory_order_relaxed);
        result["caller_allocations_measured"] = allocation_scope;
        if (!allocation_scope) { result["caller_allocations"] = nullptr; result["caller_allocation_requested_bytes"] = nullptr; }
        return result;
    }
};
thread_local Counters* caller = nullptr;
thread_local unsigned native_depth = 0;
std::atomic<Counters*> loading{nullptr};
struct CallerScope {
    Counters* previous;
    explicit CallerScope(Counters& target) : previous(caller) { caller = &target; }
    ~CallerScope() { caller = previous; }
};
struct LoadScope {
    explicit LoadScope(Counters& target) { loading.store(&target, std::memory_order_release); }
    ~LoadScope() { loading.store(nullptr, std::memory_order_release); }
};
struct Boundary {
    Counters* counter;
    Boundary() : counter(native_depth++ ? nullptr : caller ? caller : loading.load(std::memory_order_acquire)) {}
    ~Boundary() { --native_depth; }
};
void Allocation(size_t bytes) noexcept {
    if (caller) { caller->Add(Allocations); caller->Add(AllocationBytes, bytes); }
}
void* Allocate(size_t bytes, size_t alignment = 0) {
    void* result = nullptr;
    if (alignment) {
        if (posix_memalign(&result, alignment, bytes ? bytes : 1) != 0) throw std::bad_alloc();
    } else {
        result = std::malloc(bytes ? bytes : 1); if (!result) throw std::bad_alloc();
    }
    Allocation(bytes); return result;
}
template<class F>
axiom::Status ReadCall(Field call, const axiom::Slice* keys, size_t count,
                       std::vector<uint8_t>* values, axiom::Status* statuses, F&& function) {
    Boundary boundary; auto* c = boundary.counter;
    if (c) {
        c->Add(call); c->Add(ReadKeys, count);
        for (size_t n = 0; n < count; ++n) c->Add(ReadKeyBytes, keys[n].size());
    }
    auto status = function();
    if (c) for (size_t n = 0; n < count; ++n) {
        const auto& item = statuses && status.ok() ? statuses[n] : status;
        if (item.ok()) { c->Add(Found); c->Add(ReadValueBytes, values[n].size()); }
        else c->Add(item.IsNotFound() ? Missing : ReadErrors);
    }
    return status;
}
template<class F>
axiom::Status WriteCall(Field call, axiom::Slice key, axiom::Slice value, F&& function) {
    Boundary boundary; auto* c = boundary.counter;
    if (c) { c->Add(call); c->Add(WriteKeyBytes, key.size()); c->Add(WriteValueBytes, value.size()); }
    auto status = function(); if (c && !status.ok()) c->Add(WriteErrors); return status;
}
template<class F>
std::unique_ptr<axiom::Iterator> IteratorCall(F&& function) {
    Boundary boundary; if (boundary.counter) boundary.counter->Add(Iterators); return function();
}
} // namespace api_cost

void* operator new(size_t n) { return api_cost::Allocate(n); }
void* operator new[](size_t n) { return api_cost::Allocate(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }
void* operator new(size_t n, std::align_val_t a) { return api_cost::Allocate(n, static_cast<size_t>(a)); }
void* operator new[](size_t n, std::align_val_t a) { return api_cost::Allocate(n, static_cast<size_t>(a)); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { std::free(p); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { try { return api_cost::Allocate(n); } catch (...) { return nullptr; } }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { try { return api_cost::Allocate(n); } catch (...) { return nullptr; } }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void* operator new(size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { try { return api_cost::Allocate(n, static_cast<size_t>(a)); } catch (...) { return nullptr; } }
void* operator new[](size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { try { return api_cost::Allocate(n, static_cast<size_t>(a)); } catch (...) { return nullptr; } }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { std::free(p); }

using Tx = axiom::Transaction;
using Cf = axiom::ColumnFamilyHandle;
using Bytes = std::vector<uint8_t>;
using ApiSlice = axiom::Slice;
using Status = axiom::Status;

// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction3GetENS_5SliceEPSt6vectorIhSaIhEE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction3GetERKNS_18ColumnFamilyHandleENS_5SliceEPSt6vectorIhSaIhEE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction12GetForUpdateENS_5SliceEPSt6vectorIhSaIhEE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction12GetForUpdateERKNS_18ColumnFamilyHandleENS_5SliceEPSt6vectorIhSaIhEE
#define POINT_WRAPPER(name, symbol, field) \
    extern "C" Status real_##name(Tx*, ApiSlice, Bytes*) asm("__real_" symbol); \
    extern "C" Status wrap_##name(Tx* self, ApiSlice key, Bytes* value) asm("__wrap_" symbol); \
    extern "C" Status wrap_##name(Tx* self, ApiSlice key, Bytes* value) { \
        return api_cost::ReadCall(api_cost::field, &key, 1, value, nullptr, [&] { return real_##name(self, key, value); }); \
    }
#define POINT_CF_WRAPPER(name, symbol, field) \
    extern "C" Status real_##name(Tx*, const Cf&, ApiSlice, Bytes*) asm("__real_" symbol); \
    extern "C" Status wrap_##name(Tx* self, const Cf& cf, ApiSlice key, Bytes* value) asm("__wrap_" symbol); \
    extern "C" Status wrap_##name(Tx* self, const Cf& cf, ApiSlice key, Bytes* value) { \
        return api_cost::ReadCall(api_cost::field, &key, 1, value, nullptr, [&] { return real_##name(self, cf, key, value); }); \
    }
POINT_WRAPPER(get, "_ZN5axiom11Transaction3GetENS_5SliceEPSt6vectorIhSaIhEE", GetCalls)
POINT_CF_WRAPPER(get_cf, "_ZN5axiom11Transaction3GetERKNS_18ColumnFamilyHandleENS_5SliceEPSt6vectorIhSaIhEE", GetCalls)
POINT_WRAPPER(update_get, "_ZN5axiom11Transaction12GetForUpdateENS_5SliceEPSt6vectorIhSaIhEE", UpdateGetCalls)
POINT_CF_WRAPPER(update_get_cf, "_ZN5axiom11Transaction12GetForUpdateERKNS_18ColumnFamilyHandleENS_5SliceEPSt6vectorIhSaIhEE", UpdateGetCalls)

// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction8MultiGetEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction8MultiGetEPKPKNS_18ColumnFamilyHandleEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction17MultiGetForUpdateEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction17MultiGetForUpdateEPKPKNS_18ColumnFamilyHandleEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE
#define MANY_WRAPPER(name, symbol, field) \
    extern "C" Status real_##name(Tx*, const ApiSlice*, size_t, Bytes*, Status*) asm("__real_" symbol); \
    extern "C" Status wrap_##name(Tx* self, const ApiSlice* keys, size_t count, Bytes* values, Status* statuses) asm("__wrap_" symbol); \
    extern "C" Status wrap_##name(Tx* self, const ApiSlice* keys, size_t count, Bytes* values, Status* statuses) { \
        return api_cost::ReadCall(api_cost::field, keys, count, values, statuses, [&] { return real_##name(self, keys, count, values, statuses); }); \
    }
#define MANY_CF_WRAPPER(name, symbol, field) \
    extern "C" Status real_##name(Tx*, const Cf* const*, const ApiSlice*, size_t, Bytes*, Status*) asm("__real_" symbol); \
    extern "C" Status wrap_##name(Tx* self, const Cf* const* cfs, const ApiSlice* keys, size_t count, Bytes* values, Status* statuses) asm("__wrap_" symbol); \
    extern "C" Status wrap_##name(Tx* self, const Cf* const* cfs, const ApiSlice* keys, size_t count, Bytes* values, Status* statuses) { \
        return api_cost::ReadCall(api_cost::field, keys, count, values, statuses, [&] { return real_##name(self, cfs, keys, count, values, statuses); }); \
    }
MANY_WRAPPER(many, "_ZN5axiom11Transaction8MultiGetEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE", MultiGetCalls)
MANY_CF_WRAPPER(many_cf, "_ZN5axiom11Transaction8MultiGetEPKPKNS_18ColumnFamilyHandleEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE", MultiGetCalls)
MANY_WRAPPER(update_many, "_ZN5axiom11Transaction17MultiGetForUpdateEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE", UpdateMultiGetCalls)
MANY_CF_WRAPPER(update_many_cf, "_ZN5axiom11Transaction17MultiGetForUpdateEPKPKNS_18ColumnFamilyHandleEPKNS_5SliceEmPSt6vectorIhSaIhEEPNS_6StatusE", UpdateMultiGetCalls)

// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction3PutENS_5SliceES1_
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction3PutERKNS_18ColumnFamilyHandleENS_5SliceES4_
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction6DeleteENS_5SliceE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction6DeleteERKNS_18ColumnFamilyHandleENS_5SliceE
extern "C" Status real_put(Tx*, ApiSlice, ApiSlice) asm("__real__ZN5axiom11Transaction3PutENS_5SliceES1_");
extern "C" Status wrap_put(Tx*, ApiSlice, ApiSlice) asm("__wrap__ZN5axiom11Transaction3PutENS_5SliceES1_");
extern "C" Status wrap_put(Tx* self, ApiSlice key, ApiSlice value) {
    return api_cost::WriteCall(api_cost::PutCalls, key, value, [&] { return real_put(self, key, value); });
}
extern "C" Status real_put_cf(Tx*, const Cf&, ApiSlice, ApiSlice) asm("__real__ZN5axiom11Transaction3PutERKNS_18ColumnFamilyHandleENS_5SliceES4_");
extern "C" Status wrap_put_cf(Tx*, const Cf&, ApiSlice, ApiSlice) asm("__wrap__ZN5axiom11Transaction3PutERKNS_18ColumnFamilyHandleENS_5SliceES4_");
extern "C" Status wrap_put_cf(Tx* self, const Cf& cf, ApiSlice key, ApiSlice value) {
    return api_cost::WriteCall(api_cost::PutCalls, key, value, [&] { return real_put_cf(self, cf, key, value); });
}
#ifdef AXIOM_STRICT_INSERT_DIAGNOSTIC
// Count the real absence check even though it no longer crosses GetForUpdate.
// This workload has valid inserts; duplicate/errors are still distinguished.
extern "C" Status real_insert_cf(Tx*, const Cf&, ApiSlice, ApiSlice) asm("__real__ZN5axiom11Transaction6InsertERKNS_18ColumnFamilyHandleENS_5SliceES4_");
extern "C" Status wrap_insert_cf(Tx*, const Cf&, ApiSlice, ApiSlice) asm("__wrap__ZN5axiom11Transaction6InsertERKNS_18ColumnFamilyHandleENS_5SliceES4_");
extern "C" Status wrap_insert_cf(Tx* self, const Cf& cf, ApiSlice key, ApiSlice value) {
    api_cost::Boundary boundary; auto* c = boundary.counter;
    if (c) {
        c->Add(api_cost::InsertCalls); c->Add(api_cost::ReadKeys); c->Add(api_cost::ReadKeyBytes, key.size());
        c->Add(api_cost::WriteKeyBytes, key.size()); c->Add(api_cost::WriteValueBytes, value.size());
    }
    auto status = real_insert_cf(self, cf, key, value);
    if (c) {
        c->Add(status.ok() ? api_cost::Missing : status.IsInvalidArgument() ? api_cost::Found : api_cost::ReadErrors);
        if (!status.ok()) c->Add(api_cost::WriteErrors);
    }
    return status;
}
extern "C" Status real_track_cf(Tx*, const Cf&, ApiSlice) asm("__real__ZN5axiom11Transaction14TrackForUpdateERKNS_18ColumnFamilyHandleENS_5SliceE");
extern "C" Status wrap_track_cf(Tx*, const Cf&, ApiSlice) asm("__wrap__ZN5axiom11Transaction14TrackForUpdateERKNS_18ColumnFamilyHandleENS_5SliceE");
extern "C" Status wrap_track_cf(Tx* self, const Cf& cf, ApiSlice key) {
    api_cost::Boundary boundary;
    if (boundary.counter) boundary.counter->Add(api_cost::DependencyCalls);
    return real_track_cf(self, cf, key);
}
#endif
extern "C" Status real_delete(Tx*, ApiSlice) asm("__real__ZN5axiom11Transaction6DeleteENS_5SliceE");
extern "C" Status wrap_delete(Tx*, ApiSlice) asm("__wrap__ZN5axiom11Transaction6DeleteENS_5SliceE");
extern "C" Status wrap_delete(Tx* self, ApiSlice key) {
    return api_cost::WriteCall(api_cost::DeleteCalls, key, {}, [&] { return real_delete(self, key); });
}
extern "C" Status real_delete_cf(Tx*, const Cf&, ApiSlice) asm("__real__ZN5axiom11Transaction6DeleteERKNS_18ColumnFamilyHandleENS_5SliceE");
extern "C" Status wrap_delete_cf(Tx*, const Cf&, ApiSlice) asm("__wrap__ZN5axiom11Transaction6DeleteERKNS_18ColumnFamilyHandleENS_5SliceE");
extern "C" Status wrap_delete_cf(Tx* self, const Cf& cf, ApiSlice key) {
    return api_cost::WriteCall(api_cost::DeleteCalls, key, {}, [&] { return real_delete_cf(self, cf, key); });
}

// AXIOM_WRAP_SYMBOL _ZN5axiom2DB3PutERKNS_12WriteOptionsENS_5SliceES4_
// AXIOM_WRAP_SYMBOL _ZN5axiom2DB3PutERKNS_12WriteOptionsERKNS_18ColumnFamilyHandleENS_5SliceES7_
extern "C" Status real_db_put(axiom::DB*, const axiom::WriteOptions&, ApiSlice, ApiSlice) asm("__real__ZN5axiom2DB3PutERKNS_12WriteOptionsENS_5SliceES4_");
extern "C" Status wrap_db_put(axiom::DB*, const axiom::WriteOptions&, ApiSlice, ApiSlice) asm("__wrap__ZN5axiom2DB3PutERKNS_12WriteOptionsENS_5SliceES4_");
extern "C" Status wrap_db_put(axiom::DB* self, const axiom::WriteOptions& options, ApiSlice key, ApiSlice value) {
    return api_cost::WriteCall(api_cost::DirectPutCalls, key, value, [&] { return real_db_put(self, options, key, value); });
}
extern "C" Status real_db_put_cf(axiom::DB*, const axiom::WriteOptions&, const Cf&, ApiSlice, ApiSlice) asm("__real__ZN5axiom2DB3PutERKNS_12WriteOptionsERKNS_18ColumnFamilyHandleENS_5SliceES7_");
extern "C" Status wrap_db_put_cf(axiom::DB*, const axiom::WriteOptions&, const Cf&, ApiSlice, ApiSlice) asm("__wrap__ZN5axiom2DB3PutERKNS_12WriteOptionsERKNS_18ColumnFamilyHandleENS_5SliceES7_");
extern "C" Status wrap_db_put_cf(axiom::DB* self, const axiom::WriteOptions& options, const Cf& cf, ApiSlice key, ApiSlice value) {
    return api_cost::WriteCall(api_cost::DirectPutCalls, key, value, [&] { return real_db_put_cf(self, options, cf, key, value); });
}

// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction11NewIteratorERKNS_11ReadOptionsE
// AXIOM_WRAP_SYMBOL _ZN5axiom11Transaction11NewIteratorERKNS_11ReadOptionsERKNS_18ColumnFamilyHandleE
extern "C" std::unique_ptr<axiom::Iterator> real_iterator(Tx*, const axiom::ReadOptions&) asm("__real__ZN5axiom11Transaction11NewIteratorERKNS_11ReadOptionsE");
extern "C" std::unique_ptr<axiom::Iterator> wrap_iterator(Tx*, const axiom::ReadOptions&) asm("__wrap__ZN5axiom11Transaction11NewIteratorERKNS_11ReadOptionsE");
extern "C" std::unique_ptr<axiom::Iterator> wrap_iterator(Tx* self, const axiom::ReadOptions& options) {
    return api_cost::IteratorCall([&] { return real_iterator(self, options); });
}
extern "C" std::unique_ptr<axiom::Iterator> real_iterator_cf(Tx*, const axiom::ReadOptions&, const Cf&) asm("__real__ZN5axiom11Transaction11NewIteratorERKNS_11ReadOptionsERKNS_18ColumnFamilyHandleE");
extern "C" std::unique_ptr<axiom::Iterator> wrap_iterator_cf(Tx*, const axiom::ReadOptions&, const Cf&) asm("__wrap__ZN5axiom11Transaction11NewIteratorERKNS_11ReadOptionsERKNS_18ColumnFamilyHandleE");
extern "C" std::unique_ptr<axiom::Iterator> wrap_iterator_cf(Tx* self, const axiom::ReadOptions& options, const Cf& cf) {
    return api_cost::IteratorCall([&] { return real_iterator_cf(self, options, cf); });
}

namespace {
void CheckFixture(const Profile& profile) {
    Require(!profile.production && profile.plan.at("profile") == "correctness-fixture", "API diagnostic rejects representative profiles");
    Require(profile.plan.contains("expected_effective_config") &&
            profile.plan.at("expected_effective_config") == SemanticEngine::Configuration(profile.settings),
            "effective fixture configuration differs from archived qualification");
    const auto& s = profile.shape;
    Require(s.warehouses == 2 && s.districts == 2 && s.customers == 20 && s.items == 40 &&
            s.initial_orders == 20 && s.lines == 5 && s.stock_window == 20 && s.value_bytes == 128 &&
            profile.threshold == 20 && profile.loaders == 2 && profile.callers == 4 && profile.queries == 1000 &&
            profile.validation_keys == 100 && profile.seed == 20261007 &&
            profile.weights == std::array<uint64_t, 5>{45,88,92,96,100} && !profile.warmup_ns && !profile.measure_ns,
            "drift from sealed orders-performance-fixture-1 configuration");
    Require(!std::filesystem::exists(profile.plan.at("axiom_path").get<std::string>()), "diagnostic fixture path must be fresh");
}
void CheckLoad(const api_cost::Counters& counts, const Profile& profile, bool relational) {
    const auto indexes = profile.shape.warehouses * profile.shape.districts * profile.shape.initial_orders;
    Require(counts.Get(api_cost::ReadErrors) == 0 && counts.Get(api_cost::WriteErrors) == 0, "instrumented load failed");
    const auto writes = relational ? counts.Get(api_cost::PutCalls) + counts.Get(api_cost::InsertCalls) : counts.Get(api_cost::DirectPutCalls);
    Require(writes == profile.shape.records, "load wrappers missed or double-counted writes");
    Require(counts.Get(api_cost::ReadKeys) == (relational ? profile.shape.records - indexes : 0), "load wrappers missed or double-counted reads");
    Require(counts.Get(api_cost::Missing) == counts.Get(api_cost::ReadKeys), "initial insertion checks unexpectedly found rows");
}
#ifdef AXIOM_STRICT_INSERT_DIAGNOSTIC
Json CheckReadAdmission(const Profile& profile) {
    namespace r = axiom::relational;
    const auto path = profile.plan.at("axiom_path").get<std::string>() + "-read-admission";
    Require(!std::filesystem::exists(path), "read-admission fixture must be fresh");
    std::unique_ptr<r::Database> db; Check(r::Database::Open(profile.settings.options, path, &db));
    r::TableId table; Check(db->CreateTable({"admission", {{"id", r::Type::kUint64}, {"value", r::Type::kBytes}}, {0}, {}}, &table));
    std::unique_ptr<r::Transaction> tx; Check(db->BeginTransaction({}, {}, &tx));
    r::Row row{uint64_t{0}, std::string(profile.shape.value_bytes, 'x')};
    api_cost::Counters inserted, own_write, read, after_read;
    for (uint64_t n = 0; n < profile.shape.records; ++n) {
        row[0] = n;
        api_cost::CallerScope scope(inserted); Check(tx->Insert(table, row));
    }
    const auto gets = [&] {
        std::string value; Require(db->GetProperty("axiom.stats", &value), "missing engine Get counter");
        return Json::parse(value).at("gets").get<uint64_t>();
    };
    const auto before_gets = gets(); row[0] = uint64_t{0}; row[1] = std::string("first update");
    { api_cost::CallerScope scope(own_write); Check(tx->Update(table, {uint64_t{0}}, row)); }
    Require(gets() == before_gets, "own update fetched the private row from the engine");
    r::Row found;
    { api_cost::CallerScope scope(read); Check(tx->Get(table, {uint64_t{0}}, &found)); }
    Require(found == row, "read did not see own uncached update"); row[1] = std::string("second update");
    { api_cost::CallerScope scope(after_read); Check(tx->Update(table, {uint64_t{0}}, row)); }
    Require(after_read.Get(api_cost::UpdateGetCalls) == 0, "previously read row was fetched again");
#ifdef AXIOM_READ_CACHE_DIAGNOSTIC
    Require(own_write.Get(api_cost::UpdateGetCalls) == 1, "write-only rows populated the read cache");
#endif
    Check(tx->Rollback()); tx.reset(); Check(db->Close());
    return {{"rows", profile.shape.records}, {"insert_only", inserted.Report(true)},
            {"own_update", own_write.Report(true)}, {"explicit_read", read.Report(true)},
            {"update_after_read", after_read.Report(true)}, {"own_update_engine_gets", 0}};
}
#endif
}

int main(int argc, char** argv) {
    struct Redirect { std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf()); ~Redirect() { std::cout.rdbuf(original); } } redirect;
    try {
        Require(argc == 4, "usage: api_cost_diagnostic LEGACY_FIXTURE_PLAN RELATIONAL_FIXTURE_PLAN OUTPUT_JSON");
        Require(!std::filesystem::exists(argv[3]), "diagnostic output must be fresh");
        const Profile legacy_profile(argv[1]), relational_profile(argv[2]);
        CheckFixture(legacy_profile); CheckFixture(relational_profile);
        Require(legacy_profile.plan.at("axiom_path") != relational_profile.plan.at("axiom_path"), "fixture paths must differ");
        auto old_configuration = SemanticEngine::Configuration(legacy_profile.settings);
        auto new_configuration = SemanticEngine::Configuration(relational_profile.settings);
        Require(old_configuration.at("storage_backend") == "directory" && new_configuration.at("storage_backend") == "directory", "fixture must use its established directory storage");
        old_configuration.erase("storage_path"); new_configuration.erase("storage_path");
        Require(legacy_profile.plan.at("shape") == relational_profile.plan.at("shape") &&
                legacy_profile.mixed == relational_profile.mixed &&
                ReadJson(legacy_profile.plan.at("engine_profile")) == ReadJson(relational_profile.plan.at("engine_profile")) &&
                old_configuration == new_configuration,
                "paired fixture profile/configuration differs");
        Json report{{"event", "api-cost-config"}, {"scope", "correctness-fixture-only; not representative throughput"},
              {"source", AXIOM_SEALED_ORDER_COMPARISON}, {"shape", legacy_profile.plan.at("shape")},
              {"settings", SemanticEngine::Configuration(legacy_profile.settings)},
              {"notes", "Native boundary calls and user key/value bytes; point returned bytes exclude iterator scans. Allocation counts cover operator new/new[] requests on the Execute caller, including native work; exclude background threads, malloc calls, retained memory and RSS. No production timing claims."}};
        Emit(report);
#ifdef AXIOM_STRICT_INSERT_DIAGNOSTIC
        report["read_admission"] = CheckReadAdmission(relational_profile);
#endif
        SemanticEngine::CheckStorage(legacy_profile.settings, true);
        SemanticEngine::CheckStorage(relational_profile.settings, true);
        auto legacy = std::make_unique<c::LegacyEngine>(legacy_profile.plan.at("axiom_path"), legacy_profile.settings, legacy_profile.shape);
        legacy->threshold = legacy_profile.threshold;
        const uint64_t envelope = ReadJson(relational_profile.plan.at("engine_profile")).at("engines").at("axiom").at("wal_max_bytes");
        auto relational = std::make_unique<c::AxiomEngine>(relational_profile.plan.at("axiom_path"), relational_profile.settings,
            relational_profile.shape, relational_profile.threshold, envelope, true);
        api_cost::Counters legacy_load, relational_load;
        { api_cost::LoadScope scope(legacy_load); legacy->Load(legacy_profile.loaders); }
        { api_cost::LoadScope scope(relational_load); relational->Load(relational_profile.loaders); }
        CheckLoad(legacy_load, legacy_profile, false); CheckLoad(relational_load, relational_profile, true);
        legacy->Flush(); relational->Flush();
        report["load"] = {{"legacy", legacy_load.Report(false)}, {"relational", relational_load.Report(false)}};
        Emit({{"event", "api-cost-load"}, {"legacy", report["load"]["legacy"]}, {"relational", report["load"]["relational"]}});
        ValidateInitial(*legacy, legacy_profile); ValidateInitial(*relational, relational_profile);
        Require(Snapshot(*legacy) == Snapshot(*relational), "initial nine-table states differ");
        auto old_session = legacy->Connect(), new_session = relational->Connect();
        std::array<api_cost::Counters, 5> old_cost, new_cost;
        std::array<uint64_t, 5> commits{}, rollbacks{};
        Totals totals;
        for (uint64_t ordinal = 0; ordinal < legacy_profile.queries; ++ordinal) {
            const auto request = legacy_profile.Request(ordinal); const auto kind = static_cast<size_t>(request.kind);
            const bool commit = ordinal % 13 != 0; c::Outcome old_outcome, new_outcome; Status old_status, new_status;
            { api_cost::CallerScope scope(old_cost[kind]); old_cost[kind].Add(api_cost::Operations); old_status = old_session->Execute(request, &old_outcome, commit); }
            { api_cost::CallerScope scope(new_cost[kind]); new_cost[kind].Add(api_cost::Operations); new_status = new_session->Execute(request, &new_outcome, commit); }
            Check(old_status); Check(new_status);
            Require(old_outcome.order == new_outcome.order && old_outcome.amount == new_outcome.amount, "paired operation outcomes differ");
            if (commit) { ++commits[kind]; Add(&totals, request, old_outcome); } else ++rollbacks[kind];
        }
        old_session.reset(); new_session.reset();
        for (size_t kind = 0; kind < old_cost.size(); ++kind) {
            Require(old_cost[kind].Get(api_cost::Operations) > 0 && new_cost[kind].Get(api_cost::ReadKeys) > 0, "operation wrapper coverage missing");
            Require(old_cost[kind].Get(api_cost::ReadErrors) == 0 && new_cost[kind].Get(api_cost::ReadErrors) == 0 &&
                    old_cost[kind].Get(api_cost::WriteErrors) == 0 && new_cost[kind].Get(api_cost::WriteErrors) == 0, "operation boundary reported errors");
            Json operation{{"event", "api-cost-operation"}, {"kind", c::kind_names[kind]}, {"commits", commits[kind]}, {"rollbacks", rollbacks[kind]},
                  {"legacy", old_cost[kind].Report(true)}, {"relational", new_cost[kind].Report(true)}};
            report["by_kind"][c::kind_names[kind]] = operation; Emit(operation);
        }
        Validate(*legacy, legacy_profile, totals, "diagnostic-final"); Validate(*relational, relational_profile, totals, "diagnostic-final");
        const auto old_state = Snapshot(*legacy), new_state = Snapshot(*relational);
        Require(old_state == new_state, "final nine-table states differ");
        Json table_counts = Json::object(); for (auto it = old_state.begin(); it != old_state.end(); ++it) table_counts[it.key()] = it.value().size();
        legacy->Close(); relational->Close();
        report.update({{"event", "api-cost-complete"}, {"status", "PASS"}, {"paired_outcomes_equal", true}, {"initial_and_final_nine_table_states_equal", true},
              {"final_table_rows", table_counts}, {"operations", legacy_profile.queries}});
        std::ofstream output_file(argv[3]); Require(bool(output_file), "cannot open diagnostic output");
        output_file << report.dump(2) << '\n'; output_file.close(); Require(bool(output_file), "cannot write diagnostic output");
        Emit({{"event", "api-cost-complete"}, {"status", "PASS"}, {"paired_outcomes_equal", true},
              {"initial_and_final_nine_table_states_equal", true}, {"final_table_rows", table_counts}, {"output", argv[3]}});
        return 0;
    } catch (const std::exception& error) { Emit({{"event", "failure"}, {"message", error.what()}}); return 1; }
}
