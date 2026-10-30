// Included inside test_relational_layer's fixture namespace.
void CompactCodecs() {
    r::Schema scalars{"scalars", {{"i", r::Type::kInt64}, {"u", r::Type::kUint64},
        {"f", r::Type::kDouble}, {"b", r::Type::kBool}, {"text", r::Type::kText}}, {1}, {}};
    d::ValueLayout scalar_layout; scalar_layout.Compile(scalars, {0, 2, 3, 4});
    const r::Row scalar_row{INT64_MIN, UINT64_MAX, -1.25, true, std::string("h\xc3\xa9llo")};
    std::string scalar_bytes; Ok(d::EncodeValue(scalars, scalar_layout, scalar_row, &scalar_bytes));
    r::Row scalar_result(5); scalar_result[1] = UINT64_MAX;
    Ok(d::DecodeValue(scalars, scalar_layout, scalar_bytes, &scalar_result)); Check(scalar_result == scalar_row, "compact scalar/UTF8 round trip");
    auto corrupt_bool = scalar_bytes; corrupt_bool[17] = 2;
    Check(d::DecodeValue(scalars, scalar_layout, corrupt_bool, &scalar_result).IsCorruption(), "compact boolean accepted noncanonical value");
    r::Schema schema{"compact", {{"id", r::Type::kUint64}, {"first", r::Type::kBytes},
        {"number", r::Type::kInt64, true}, {"last", r::Type::kBytes, true}}, {0}, {}};
    d::ValueLayout layout; layout.Compile(schema, {1, 2, 3});
    Check(layout.nullable == 2 && layout.header == 2, "nullable-only layout differs");
    std::string large(65537, '\0'); for (size_t n = 0; n < large.size(); ++n) large[n] = static_cast<char>(n * 79);
    for (bool missing_number : {false, true}) for (bool missing_tail : {false, true}) {
        r::Row row{uint64_t{9}, std::string("a\0z", 3), int64_t{-39}, large};
        if (missing_number) row[2] = std::monostate{};
        if (missing_tail) row[3] = std::monostate{};
        std::string bytes; Ok(d::EncodeValue(schema, layout, row, &bytes));
        r::Row decoded(4); decoded[0] = row[0]; Ok(d::DecodeValue(schema, layout, bytes, &decoded));
        Check(decoded == row, "compact arbitrary bytes / nullable round trip");
        const size_t expected = 2 + 4 + 3 + (missing_number ? 0 : 8) + (missing_tail ? 0 : large.size());
        Check(bytes.size() == expected, "compact length accounting differs");
        auto corrupt = bytes; corrupt[1] |= char(0x80);
        Check(d::DecodeValue(schema, layout, corrupt, &decoded).IsCorruption(), "compact reserved null bit accepted");
        corrupt = bytes; corrupt[0] = 1;
        Check(d::DecodeValue(schema, layout, corrupt, &decoded).IsCorruption(), "wrong compact version accepted");
        Check(d::DecodeValue(schema, layout, {bytes.data(), 4}, &decoded).IsCorruption(), "truncated length accepted");
        if (missing_tail) Check(d::DecodeValue(schema, layout, bytes + "x", &decoded).IsCorruption(), "NULL tail consumed unexpected bytes");
    }
    r::Row empty{uint64_t{9}, std::string{}, std::monostate{}, std::string{}}, null = empty;
    null[3] = std::monostate{}; std::string a, b;
    Ok(d::EncodeValue(schema, layout, empty, &a)); Ok(d::EncodeValue(schema, layout, null, &b));
    Check(a != b, "compact NULL and empty bytes conflated");
    // Only the last PHYSICAL field can consume the record remainder.
    layout.Compile(schema, {1, 2}); empty[2] = int64_t{27};
    Ok(d::EncodeValue(schema, layout, empty, &a));
    Check(a.size() == 2 + 4 + 8, "nonterminal string lost its length");
    r::Row decoded(4); Ok(d::DecodeValue(schema, layout, a, &decoded));
    Check(decoded[1] == empty[1] && decoded[2] == empty[2], "string before number decoded incorrectly");
    layout.Compile(schema, {}); Ok(d::EncodeValue(schema, layout, empty, &a));
    Check(a.empty(), "zero-column value has a header");
    Ok(d::DecodeValue(schema, layout, a, &decoded));
    Check(d::DecodeValue(schema, layout, "x", &decoded).IsCorruption(), "empty layout accepted bytes");
    schema.columns[3].type = r::Type::kText; layout.Compile(schema, {3});
    const std::string bad_text("\2\0\xc0\x80", 4);
    Check(d::DecodeValue(schema, layout, bad_text, &decoded).IsCorruption(), "compact malformed UTF8 accepted");
    std::vector<uint64_t> ids{0, 1, 254, 255, 256, 65535, 65536, uint64_t{1} << 32, UINT64_MAX};
    std::string previous;
    for (auto id : ids) {
        auto key = d::RowPrefix(id, 2);
        if (!previous.empty()) {
            Check(axiom::Slice(previous).compare(key) < 0, "compact IDs are not ordered");
            Check(key.compare(0, previous.size(), previous) != 0, "compact ID namespaces overlap");
        }
        Check(d::IndexPrefix(id, id, 2).find(d::IndexTablePrefix(id, 2)) == 0, "index table prefix differs");
        previous = std::move(key);
    }
    Check(d::RowPrefix(1, 2).size() == 3 && d::RowPrefix(UINT64_MAX, 2).size() == 10, "compact ID width");
}

void CompactStorage(const std::string& path) {
    auto db = Open(path); r::Schema line; line.name = "lines";
    for (size_t n = 0; n < 9; ++n) line.columns.push_back({"c" + std::to_string(n), r::Type::kUint64});
    line.columns.push_back({"payload", r::Type::kBytes}); line.primary_key = {0, 1, 2, 3};
    line.indexes = {{"by_item", {4}, {}, false}};
    r::TableId table, queue;
    Ok(db->CreateTable(line, &table));
    r::Schema queued{"queue", {{"id", r::Type::kBytes}}, {0}, {}};
    Ok(db->CreateTable(queued, &queue));
    r::Schema typed{"typed", {{"bytes", r::Type::kBytes}, {"number", r::Type::kDouble},
        {"id", r::Type::kUint64}, {"flag", r::Type::kBool}, {"text", r::Type::kText}}, {2, 0}, {}};
    r::TableId typed_id; Ok(db->CreateTable(typed, &typed_id));
    const r::Row typed_row{std::string("a\0b", 3), -1.25, UINT64_MAX, true, std::string("hello")};
    const r::Row typed_key{UINT64_MAX, std::string("a\0b", 3)};
    r::Row row; for (uint64_t n = 1; n <= 9; ++n) row.emplace_back(n);
    row.emplace_back(std::string(87, '\0'));
    const r::Row key{uint64_t{1}, uint64_t{2}, uint64_t{3}, uint64_t{4}};
    const r::Row queue_key{std::string("key\0\xff", 5)};
    auto tx = Begin(*db); Ok(tx->Insert(table, row)); Ok(tx->Insert(queue, queue_key)); Ok(tx->Insert(typed_id, typed_row)); Ok(tx->Commit());
    tx = Begin(*db); r::Row result; Ok(tx->Get(queue, queue_key, &result)); Check(result == queue_key, "key-only bytes row mismatch");
    Ok(tx->Get(typed_id, typed_key, &result)); Check(result == typed_row, "nonleading primary columns reconstructed incorrectly");
    Check(Scan(*tx, typed_id) == std::vector<r::Row>{typed_row}, "nonleading primary scan differs");
    Check(Scan(*tx, table) == std::vector<r::Row>{row}, "compact table scan mismatch"); Ok(tx->Rollback()); tx.reset();
    r::Schema described; Ok(db->DescribeTable(table, &described)); Ok(db->Close()); db.reset();
    std::unique_ptr<axiom::DB> raw; Ok(axiom::DB::Open(FixtureOptions(), path, &raw));
    std::unique_ptr<axiom::ColumnFamilyHandle> family; Ok(raw->GetColumnFamily("axiom.relational.v1", &family));
    std::vector<uint8_t> value; std::string tuple; Ok(d::EncodeTuple(line, line.primary_key, key, true, &tuple));
    const auto row_key = d::RowPrefix(table, 2) + tuple;
    Ok(raw->Get({}, *family, row_key, &value));
    Check(row_key.size() == 40 && value.size() == 128, "OrderLine did not shrink to 168 bytes");
    Ok(d::EncodeTuple(queued, queued.primary_key, queue_key, true, &tuple));
    Ok(raw->Get({}, *family, d::RowPrefix(queue, 2) + tuple, &value)); Check(value.empty(), "key-only row stored payload");
    const auto lower = d::IndexPrefix(table, described.indexes[0].id, 2);
    const auto upper = *axiom::encoding::PrefixSuccessor(lower);
    axiom::ReadOptions options; options.iterate_lower_bound = lower; options.iterate_upper_bound = upper;
    auto cursor = raw->NewIterator(options, *family); cursor->SeekToFirst();
    Check(cursor->Valid() && cursor->value().empty(), "nonunique empty include stored payload"); cursor.reset();
    Ok(raw->Get({}, *family, d::CatalogKey(), &value)); const auto catalog = nlohmann::json::parse(value);
    Check(catalog.at("format") == 3 && catalog.at("tables")[0].at("storage_format") == 2, "compact old-reader barrier missing");
    Ok(raw->Close()); family.reset(); raw.reset();
    db = Open(path); tx = Begin(*db); Ok(tx->Get(table, key, &result)); Check(result == row, "compact reopen differs");
    Ok(tx->Rollback()); Ok(db->Close());
}

void LegacyCompatibility(const std::string& path) {
    auto schema = Accounts(); schema.indexes = {{"old_group", {1}, {3}, false}}; schema.indexes[0].id = 1;
    nlohmann::json table{{"id", 1}, {"name", schema.name}, {"generation", 1}, {"primary", schema.primary_key},
        {"columns", nlohmann::json::array()}, {"indexes", nlohmann::json::array()}};
    for (const auto& column : schema.columns) table["columns"].push_back({{"name", column.name}, {"type", unsigned(column.type)}, {"nullable", column.nullable}});
    table["indexes"].push_back({{"id", 1}, {"name", "old_group"}, {"columns", {1}}, {"include", {3}}, {"unique", false}, {"nulls_distinct", true}, {"state", 1}});
    nlohmann::json catalog{{"format", 1}, {"next_table", 2}, {"next_index", 2}, {"tables", {table}}, {"garbage", nlohmann::json::array()}};
    std::unique_ptr<axiom::DB> raw; Ok(axiom::DB::Open(FixtureOptions(), path, &raw));
    std::unique_ptr<axiom::ColumnFamilyHandle> family; Ok(raw->CreateColumnFamily("axiom.relational.v1", {}, &family));
    Ok(raw->Put(Writes(), *family, d::CatalogKey(), catalog.dump()));
    const auto original = Account(1, 2, 100); std::string primary, value, indexed, included;
    Ok(d::EncodeTuple(schema, {0}, {uint64_t{1}}, true, &primary));
    Ok(d::EncodeRow(schema, d::AllColumns(schema), original, &value));
    Ok(raw->Put(Writes(), *family, d::RowPrefix(1) + primary, value));
    Ok(d::EncodeTuple(schema, {1}, {int64_t{2}}, true, &indexed));
    Ok(d::EncodeRow(schema, {3}, {int64_t{100}}, &included));
    Ok(raw->Put(Writes(), *family, d::IndexPrefix(1, 1) + indexed + primary, included));
    Ok(raw->Close()); family.reset(); raw.reset();
    auto db = Open(path); auto tx = Begin(*db); r::Row found;
    Ok(tx->Get(1, {uint64_t{1}}, &found)); Check(found == original, "legacy row decode differs");
    Check(Scan(*tx, 1, "old_group") == std::vector<r::Row>{original}, "legacy covering/base index differs");
    auto updated = Account(1, 4, 200); Ok(tx->Update(1, {uint64_t{1}}, updated)); Ok(tx->Commit());
    Ok(db->CreateIndex(1, {"legacy_added", {3}, {2}}));
    r::TableId modern; auto next_schema = Accounts(); next_schema.name = "modern";
    Ok(db->CreateTable(next_schema, &modern)); tx = Begin(*db); Ok(tx->Insert(modern, original)); Ok(tx->Commit());
    tx.reset(); Ok(db->Close()); db.reset(); db = Open(path);
    tx = Begin(*db); Ok(tx->Get(1, {uint64_t{1}}, &found)); Check(found == updated, "mixed catalog reinterpreted legacy row");
    Ok(tx->Get(modern, {uint64_t{1}}, &found)); Check(found == original, "mixed catalog lost compact row");
    Check(Scan(*tx, 1, "legacy_added") == std::vector<r::Row>{updated}, "legacy online index format changed");
    Ok(tx->Rollback()); Ok(db->DropIndex(1, "old_group")); Ok(db->DropTable(modern));
    tx = Begin(*db); Ok(tx->Get(1, {uint64_t{1}}, &found)); Check(found == updated, "compact reclamation damaged legacy namespace");
    Ok(tx->Rollback()); tx.reset(); Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(FixtureOptions(), path, &raw)); Ok(raw->GetColumnFamily("axiom.relational.v1", &family));
    std::vector<uint8_t> bytes; Ok(raw->Get({}, *family, d::RowPrefix(1) + primary, &bytes));
    r::Row decoded; Ok(d::DecodeRow(schema, d::AllColumns(schema), {bytes.data(), bytes.size()}, &decoded));
    Check(decoded == updated, "legacy writes migrated encoding implicitly");
    Ok(raw->Close());
}
