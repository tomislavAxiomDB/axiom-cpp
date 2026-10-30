// Included inside the fixture namespace in test_relational_layer.cpp.
uint64_t PointLookups(r::Database& db) {
    std::string text; Check(db.GetProperty("axiom.stats", &text), "read statistics unavailable");
    return nlohmann::json::parse(text).at("gets");
}
// Verification deliberately replays each snapshot lookup through the old
// resolver. Keep exact read-work assertions, including that additional call.
#if defined(AXIOM_MERGE_LOCALIZE_VERIFY) && AXIOM_MERGE_LOCALIZE_VERIFY
constexpr uint64_t kPointLookupCopies = 2;
#else
constexpr uint64_t kPointLookupCopies = 1;
#endif
void ReadReuse(const std::string& path) {
    auto db = Open(path); r::TableId plain, indexed;
    r::Schema schema{"plain", {{"id", r::Type::kUint64}, {"body", r::Type::kBytes}}, {0}, {}};
    Ok(db->CreateTable(schema, &plain)); Ok(db->CreateTable(Accounts(), &indexed));
    auto tx = Begin(*db);
    Ok(tx->Insert(plain, {uint64_t{1}, std::string(65537, 'a')}));
    Ok(tx->Insert(plain, {uint64_t{2}, std::string("two")}));
    Ok(tx->Insert(indexed, Account(1, 2, 100))); Ok(tx->Commit()); Ok(db->Flush());

    // Ordinary reads can authorize an update: the resulting write retains
    // native conflict validation even without an initial GetForUpdate.
    tx = Begin(*db); r::Row row; Ok(tx->Get(plain, {uint64_t{1}}, &row));
    auto lookups = PointLookups(*db); row[1] = std::string("changed");
    Ok(tx->Update(plain, {uint64_t{1}}, row));
    Check(PointLookups(*db) == lookups, "Update reread an already decoded row");
    Ok(tx->Delete(plain, {uint64_t{1}}));
    Ok(tx->Insert(plain, {uint64_t{1}, std::string("reinserted")}));
    Check(PointLookups(*db) == lookups, "own delete/reinsert repeated a point read");
    Check(tx->Insert(plain, {uint64_t{1}, std::string("duplicate")}).IsInvalidArgument(), "cached own insert lost strictness");
    Check(!tx->Commit().ok(), "failed duplicate committed prior mutations"); Ok(tx->Rollback());

    tx = Begin(*db); r::TableId tables[] = {plain, plain, indexed};
    r::Row keys[] = {{uint64_t{1}}, {uint64_t{2}}, {uint64_t{1}}}, rows[3]; axiom::Status statuses[3];
    Ok(tx->MultiGetForUpdate(tables, keys, 3, rows, statuses)); for (const auto& s : statuses) Ok(s);
    lookups = PointLookups(*db); rows[0][1] = std::string("first"); rows[1][1] = std::string("second");
    Ok(tx->Update(plain, keys[0], rows[0])); Ok(tx->Update(plain, keys[1], rows[1]));
    Check(PointLookups(*db) == lookups, "batched read became serial update rereads");
    rows[2][1] = int64_t{7}; rows[2][2] = std::string("new-email"); rows[2][3] = int64_t{200};
    Ok(tx->Update(indexed, keys[2], rows[2]));
    Ok(tx->SetSavePoint()); auto temporary = rows[2]; temporary[2] = std::string("temporary");
    Ok(tx->Update(indexed, keys[2], temporary)); Ok(tx->SetSavePoint());
    Ok(tx->Delete(indexed, keys[2])); Ok(tx->Insert(indexed, Account(1, 9, 999)));
    Ok(tx->RollbackToSavePoint()); Ok(tx->Get(indexed, keys[2], &row)); Check(row == temporary, "nested rollback retained stale evidence");
    Ok(tx->RollbackToSavePoint());
    auto final = rows[2]; final[1] = int64_t{8}; final[2] = std::string("final-email"); final[3] = int64_t{300};
    Ok(tx->Update(indexed, keys[2], final)); Ok(tx->Commit());
    tx = Begin(*db); Check(Scan(*tx, indexed, "email") == std::vector<r::Row>{final}, "cached old unique owner was incorrect");
    Check(Scan(*tx, indexed, "group_balance") == std::vector<r::Row>{final}, "cached covering before-image was incorrect"); Ok(tx->Rollback());

    // A concurrent commit cannot become an accepted lost update just because
    // the old row came from an observation instead of a second engine read.
    tx = Begin(*db); Ok(tx->Get(plain, {uint64_t{1}}, &row));
    auto writer = Begin(*db); Ok(writer->Update(plain, {uint64_t{1}}, {uint64_t{1}, std::string("winner")})); Ok(writer->Commit());
    Ok(tx->Update(plain, {uint64_t{1}}, {uint64_t{1}, std::string("loser")}));
    Check(tx->Commit().IsBusy(), "cached ordinary read lost write conflict protection"); Ok(tx->Rollback());

    tx = Begin(*db); Check(tx->Get(plain, {uint64_t{99}}, &row).IsNotFound(), "expected missing row");
    lookups = PointLookups(*db); Ok(tx->Delete(plain, {uint64_t{99}}));
    Check(PointLookups(*db) == lookups, "absence dependency tracking fetched a value");
    writer = Begin(*db); Ok(writer->Insert(plain, {uint64_t{99}, std::string("concurrent")})); Ok(writer->Commit());
    Check(tx->Commit().IsBusy(), "cached absent delete lost its read dependency"); Ok(tx->Rollback());

    // A cached negative followed by Insert must also reject a concurrent claim.
    tx = Begin(*db); Check(tx->Get(plain, {uint64_t{100}}, &row).IsNotFound(), "expected missing insertion key");
    writer = Begin(*db); Ok(writer->Insert(plain, {uint64_t{100}, std::string("winner")})); Ok(writer->Commit());
    lookups = PointLookups(*db); Ok(tx->Insert(plain, {uint64_t{100}, std::string("loser")}));
    Check(PointLookups(*db) == lookups, "known-negative Insert repeated its lookup");
    Check(tx->Commit().IsBusy(), "cached negative bypassed concurrent insert validation"); Ok(tx->Rollback());
    for (bool present : {false, true}) {
        const r::Row key{present ? uint64_t{2} : uint64_t{102}};
        tx = Begin(*db); const auto read = tx->Get(plain, key, &row);
        Check(present ? read.ok() : read.IsNotFound(), "unexpected rollback fixture presence");
        Ok(tx->SetSavePoint());
        Ok(tx->Upsert(plain, {key[0], std::string("discarded")})); Ok(tx->RollbackToSavePoint());
        writer = Begin(*db); Ok(writer->Upsert(plain, {key[0], std::string("concurrent")})); Ok(writer->Commit());
        Check(tx->Commit().IsBusy(), "rolled-back cached mutation lost retained dependency"); Ok(tx->Rollback());
    }
    for (bool serializable : {false, true}) {
        axiom::TransactionOptions options; options.serializable = serializable;
        options.mode = axiom::TransactionOptions::Mode::kPessimistic; options.lock_timeout_ms = 0;
        Ok(db->BeginTransaction(Writes(), options, &tx));
        Ok(tx->Get(plain, {uint64_t{2}}, &row)); lookups = PointLookups(*db);
        row[1] = std::string("owned"); Ok(tx->Update(plain, {uint64_t{2}}, row));
        Check(PointLookups(*db) == lookups, "pessimistic cached update reread the row");
        Ok(db->BeginTransaction(Writes(), options, &writer));
        Check(!writer->GetForUpdate(plain, {uint64_t{2}}, &row).ok(), "cached update failed to retain key ownership");
        Ok(writer->Rollback());
        Check(tx->Get(plain, {uint64_t{101}}, &row).IsNotFound(), "expected pessimistic missing key");
        lookups = PointLookups(*db); Ok(tx->Delete(plain, {uint64_t{101}}));
        Check(PointLookups(*db) == lookups, "pessimistic absence tracking fetched the row");
        Ok(db->BeginTransaction(Writes(), options, &writer));
        const auto blocked = writer->GetForUpdate(plain, {uint64_t{101}}, &row);
        Check(!blocked.ok() && !blocked.IsNotFound(), "cached absent delete failed to retain ownership");
        Ok(writer->Rollback()); Ok(tx->Commit());
    }
    Ok(db->Close()); db.reset(); db = Open(path);
    tx = Begin(*db); Ok(tx->Get(plain, {uint64_t{1}}, &row));
    Check(row == r::Row{uint64_t{1}, std::string("winner")}, "failed cached update persisted after reopen");
    Check(Scan(*tx, indexed, "email") == std::vector<r::Row>{final}, "reused index state did not survive reopen");
    Ok(tx->Rollback()); Ok(db->Close());
}

void ReadCacheAdmission(const std::string& path) {
    auto db = Open(path); r::TableId indexed, self;
    Ok(db->CreateTable(Accounts(), &indexed));
    r::Schema schema{"self", {{"id", r::Type::kUint64}, {"parent", r::Type::kUint64, true}},
        {0}, {{"parent", {1}}}, {{"parent", {1}, 0, {0}}}};
    Ok(db->CreateTable(schema, &self));

    // Newly written rows are still visible through native private writes,
    // including before-images needed to maintain unique and covering indexes.
    auto tx = Begin(*db); auto first = Account(1, 2, 100), changed = Account(1, 3, 200);
    changed[2] = std::string("changed");
    Ok(tx->Insert(indexed, first)); auto gets = PointLookups(*db);
    Ok(tx->Update(indexed, {uint64_t{1}}, changed));
    // The changed unique-index key needs one absence lookup. The verification
    // build deliberately repeats that lookup through the independent resolver;
    // both count in axiom.stats. A base-row reread would add another lookup
    // (another pair in verification), so retain an exact count in both builds.
    Check(PointLookups(*db) == gets + kPointLookupCopies, "uncached own update reread the base row from the engine");
    Ok(tx->Delete(indexed, {uint64_t{1}})); Ok(tx->Insert(indexed, first));
    Ok(tx->SetSavePoint()); Ok(tx->Delete(indexed, {uint64_t{1}}));
    Ok(tx->RollbackToSavePoint());
    Check(tx->Insert(indexed, first).IsInvalidArgument(), "uncached private insert lost strictness after rollback");
    Ok(tx->Rollback());

    tx = Begin(*db); Ok(tx->Upsert(indexed, first));
    Ok(tx->Update(indexed, {uint64_t{1}}, changed));
    r::Row row; Ok(tx->Get(indexed, {uint64_t{1}}, &row)); Check(row == changed, "read lost uncached own write");
    Ok(tx->Delete(indexed, {uint64_t{1}})); Ok(tx->Insert(indexed, first));
    Ok(tx->Update(indexed, {uint64_t{1}}, changed)); Ok(tx->Commit());
    tx = Begin(*db);
    Check(Scan(*tx, indexed, "email") == std::vector<r::Row>{changed}, "uncached writes left stale unique entries");
    Check(Scan(*tx, indexed, "group_balance") == std::vector<r::Row>{changed}, "uncached writes left stale covering entries");
    Ok(tx->Rollback());

    // A cached negative must become present before this insertion checks its
    // own FK. Parent probes can grow the map; do not retain its iterator then.
    tx = Begin(*db); Check(tx->Get(self, {uint64_t{1}}, &row).IsNotFound(), "expected missing self parent");
    Ok(tx->Insert(self, {uint64_t{1}, uint64_t{1}}));
    Ok(tx->Insert(self, {uint64_t{2}, uint64_t{1}})); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->Insert(self, {uint64_t{3}, uint64_t{3}}));
    Ok(tx->Insert(self, {uint64_t{4}, uint64_t{3}}));
    Ok(tx->Get(self, {uint64_t{3}}, &row));
    Check(tx->Delete(self, {uint64_t{3}}).IsInvalidArgument(), "private parent bypassed RESTRICT"); Ok(tx->Rollback());
    Ok(db->Close()); db.reset(); db = Open(path);
    tx = Begin(*db); Check(Scan(*tx, indexed, "email") == std::vector<r::Row>{changed}, "uncached writes did not recover");
    Check(Scan(*tx, self).size() == 2, "failed private FK mutations persisted");
    Ok(tx->Rollback()); Ok(db->Close());
}

void StrictNativeInsert(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(FixtureOptions(), path, &db));
    const auto begin = [&](axiom::TransactionOptions options = {}) {
        std::unique_ptr<axiom::Transaction> tx; Ok(db->BeginTransaction(Writes(), options, &tx)); return tx;
    };
    auto left = begin(), right = begin();
    Ok(left->Insert("race", "left")); Ok(right->Insert("race", "right"));
    Ok(left->Commit()); Check(right->Commit().IsBusy(), "two strict native inserts committed"); Ok(right->Rollback());
    auto tx = begin(); Check(tx->Insert("race", "duplicate").IsInvalidArgument(), "pre-snapshot duplicate accepted"); Ok(tx->Rollback());
    tx = begin(); Ok(tx->Insert("empty", {})); Check(tx->Insert("empty", {}).IsInvalidArgument(), "empty value treated as absent");
    Ok(tx->Delete("empty")); Ok(tx->Insert("empty", "reinsert")); Ok(tx->Commit());
    tx = begin(); Ok(tx->SetSavePoint()); Ok(tx->Insert("savepoint", "temporary")); Ok(tx->RollbackToSavePoint());
    Ok(tx->Insert("savepoint", "final")); Ok(tx->Commit());
    tx = begin(); Ok(tx->SetSavePoint()); Ok(tx->Insert("discarded", "temporary")); Ok(tx->RollbackToSavePoint());
    right = begin(); Ok(right->Insert("discarded", "concurrent")); Ok(right->Commit());
    Check(tx->Commit().IsBusy(), "rolled-back insertion lost its retained absence dependency"); Ok(tx->Rollback());
    tx = begin(); Ok(tx->TrackForUpdate(db->DefaultColumnFamily(), "tracked"));
    right = begin(); Ok(right->Insert("tracked", "changed")); Ok(right->Commit());
    Check(tx->Commit().IsBusy(), "tracking-only dependency was not validated"); Ok(tx->Rollback());
    axiom::TransactionOptions pessimistic; pessimistic.mode = axiom::TransactionOptions::Mode::kPessimistic;
    pessimistic.lock_timeout_ms = 0;
    left = begin(pessimistic); right = begin(pessimistic);
    Ok(left->Insert("owned", "left")); Check(!right->Insert("owned", "right").ok(), "strict insert lost pessimistic ownership");
    Ok(right->Rollback()); Ok(left->Commit());
    Ok(db->Close());
}

void ReuseForeignKeys(const std::string& path) {
    auto db = Open(path); r::TableId parent, child;
    r::Schema p{"parents", {{"body", r::Type::kBytes}, {"id", r::Type::kBytes},
        {"part", r::Type::kInt64}, {"alternate", r::Type::kText}}, {2, 1}, {{"alternate", {3}, {}, true}}};
    Ok(db->CreateTable(p, &parent));
    r::Schema c{"children", {{"id", r::Type::kUint64}, {"part", r::Type::kInt64},
        {"parent", r::Type::kBytes}, {"alternate", r::Type::kText, true}}, {0},
        {{"parent", {1, 2}}, {"alternate", {3}}},
        {{"primary", {1, 2}, parent, {2, 1}}, {"alternate", {3}, parent, {3}}}};
    Ok(db->CreateTable(c, &child));
    const std::string key("a\0\xff", 3), other(1024, 'b');
    const r::Row pk{int64_t{-8}, key};
    r::Row original{std::string(65537, 'x'), key, int64_t{-8}, std::string("first")};
    auto tx = Begin(*db); Ok(tx->Insert(parent, original));
    Ok(tx->Insert(parent, {std::string("second"), other, int64_t{9}, std::string("second")}));
    Ok(tx->Commit());
    tx = Begin(*db); r::Row read; Ok(tx->Get(parent, pk, &read));
    auto gets = PointLookups(*db);
    Ok(tx->Insert(child, {uint64_t{1}, int64_t{-8}, key, std::monostate{}}));
    Ok(tx->Insert(child, {uint64_t{2}, int64_t{-8}, key, std::monostate{}}));
    Check(PointLookups(*db) == gets + 2 * kPointLookupCopies, "FK reread an already observed primary parent");
    Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->Get(parent, pk, &read));
    Check(tx->Delete(parent, pk).IsInvalidArgument(), "cached composite parent bypassed RESTRICT"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->Get(child, {uint64_t{1}}, &read));
    read[1] = int64_t{9}; read[2] = other; read[3] = std::string("second");
    Ok(tx->Update(child, {uint64_t{1}}, read));
    Ok(tx->Get(child, {uint64_t{2}}, &read)); Ok(tx->Delete(child, {uint64_t{2}}));
    Ok(tx->Get(parent, pk, &read)); Ok(tx->Delete(parent, pk)); Ok(tx->Commit());
    tx = Begin(*db); const r::Row other_pk{int64_t{9}, other}; Ok(tx->Get(parent, other_pk, &read));
    auto changed = read; changed[3] = std::string("changed");
    Check(tx->Update(parent, other_pk, changed).IsInvalidArgument(), "cached unique parent lost referenced before-image"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->Get(child, {uint64_t{1}}, &read)); Ok(tx->Delete(child, {uint64_t{1}}));
    Ok(tx->Get(parent, other_pk, &read)); Ok(tx->Update(parent, other_pk, changed)); Ok(tx->Commit());
    // An ordinary cached parent read acquires a dependency before FK reuse.
    tx = Begin(*db); Ok(tx->Get(parent, other_pk, &read));
    auto writer = Begin(*db); Ok(writer->Delete(parent, other_pk)); Ok(writer->Commit());
    Ok(tx->Insert(child, {uint64_t{3}, int64_t{9}, other, std::monostate{}}));
    Check(tx->Commit().IsBusy(), "cached FK accepted a concurrently deleted parent"); Ok(tx->Rollback());
    Ok(db->Close()); db.reset(); db = Open(path);
    tx = Begin(*db); Check(Scan(*tx, child).empty(), "failed FK transaction survived reopen");
    Check(Scan(*tx, parent).empty(), "cached parent deletion did not persist"); Ok(tx->Rollback()); Ok(db->Close());
}

void StrictInsertSpecialValues(const std::string& path) {
    class Clock final : public axiom::Clock {
    public:
        std::atomic<uint64_t> now{100000000};
        uint64_t NowMicros() const noexcept override { return now.load(); }
    };
    class Append final : public axiom::MergeOperator {
    public:
        const char* Name() const override { return "strict-insert.append.v1"; }
        axiom::Status PartialMerge(axiom::Slice, axiom::Slice a, axiom::Slice b, std::vector<uint8_t>* out) const override {
            out->clear();
            if (!a.empty()) out->insert(out->end(), a.data(), a.data() + a.size());
            if (!b.empty()) out->insert(out->end(), b.data(), b.data() + b.size());
            return {};
        }
        axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand, std::vector<uint8_t>* out) const override {
            return PartialMerge(key, base ? *base : axiom::Slice{}, operand, out);
        }
    };
    auto clock = std::make_shared<Clock>(); auto options = FixtureOptions();
    options.clock = clock; options.ttl_seconds["default"] = 10;
    options.merge_operators["default"] = std::make_shared<Append>();
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    const auto begin = [&] {
        std::unique_ptr<axiom::Transaction> tx; Ok(db->BeginTransaction(Writes(), {}, &tx)); return tx;
    };
    Ok(db->Put(Writes(), "expires", "old")); Ok(db->Flush());
    auto old = begin(); clock->now = 200000000;
    Check(old->Insert("expires", "new").IsInvalidArgument(), "strict insert ignored snapshot TTL visibility"); Ok(old->Rollback());
    auto tx = begin(); Ok(tx->Insert("expires", "fresh"));
    clock->now = 300000000;
    Check(tx->Insert("expires", "duplicate").IsInvalidArgument(), "private insertion spent TTL before commit"); Ok(tx->Commit());
    std::vector<uint8_t> bytes; Ok(db->Get({}, "expires", &bytes));
    Check(std::string(bytes.begin(), bytes.end()) == "fresh", "strict insert did not stamp TTL at commit");
    tx = begin(); Ok(tx->Merge("merged", "operand"));
    Check(tx->Insert("merged", "duplicate").IsInvalidArgument(), "pending merge treated as absence");
    Ok(tx->Delete("merged")); Ok(tx->Insert("merged", "replacement")); Ok(tx->Commit());
    Ok(db->Get({}, "merged", &bytes)); Check(std::string(bytes.begin(), bytes.end()) == "replacement", "merge delete/reinsert changed value");
    Ok(db->Put(Writes(), "range", "old")); Ok(db->DeleteRange(Writes(), "range", "ranges"));
    tx = begin(); Ok(tx->Insert("range", "new")); Ok(tx->Commit());
    Ok(db->Close());
}
