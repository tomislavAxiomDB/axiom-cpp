// Call-count regression for the real WiredTiger adapter, with a fake cursor.
// Uses SDK declarations but does not open a database or touch storage.
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "wiredtiger/wiredtiger_db.h"

namespace ycsbc {
struct WTDBTestAccess {
  static void Bind(WTDB& db, WT_CURSOR& cursor, unsigned fields) {
    db.fieldcount_ = fields;
    db.cursor_ = &cursor;
    db.method_update_ = &WTDB::UpdateSingleEntry;
    db.method_read_ = &WTDB::ReadSingleEntry;
  }
  static std::vector<DB::Field> Decode(WTDB& db, const std::string& bytes) {
    std::vector<DB::Field> fields;
    db.DeserializeRow(&fields, bytes.data(), bytes.size());
    return fields;
  }
};
}  // namespace ycsbc

namespace {
void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Cursor {
  WT_CURSOR api{};
  static thread_local Cursor* active;
  std::string key, value, stored_key, stored_value;
  bool present = false;
  int searches = 0, gets = 0, inserts = 0, updates = 0, resets = 0, write_error = 0;

  Cursor() {
    Check(active == nullptr, "nested fake cursor");
    active = this;
    api.set_key = SetKey;
    api.set_value = SetValue;
    api.search = Search;
    api.get_value = GetValue;
    api.insert = Insert;
    api.update = Update;
    api.reset = Reset;
  }
  ~Cursor() { active = nullptr; }
  static Cursor& From(WT_CURSOR* cursor) {
    Check(active && cursor == &active->api, "wrong cursor ownership");
    return *active;
  }
  static void SetKey(WT_CURSOR* cursor, ...) {
    va_list args;
    va_start(args, cursor);
    const WT_ITEM* item = va_arg(args, WT_ITEM*);
    From(cursor).key.assign(static_cast<const char*>(item->data), item->size);
    va_end(args);
  }
  static void SetValue(WT_CURSOR* cursor, ...) {
    va_list args;
    va_start(args, cursor);
    const WT_ITEM* item = va_arg(args, WT_ITEM*);
    From(cursor).value.assign(static_cast<const char*>(item->data), item->size);
    va_end(args);
  }
  static int Search(WT_CURSOR* cursor) {
    auto& c = From(cursor);
    ++c.searches;
    return c.present && c.key == c.stored_key ? 0 : WT_NOTFOUND;
  }
  static int Reset(WT_CURSOR* cursor) {
    ++From(cursor).resets;
    return 0;
  }
  static int GetValue(WT_CURSOR* cursor, ...) {
    auto& c = From(cursor);
    ++c.gets;
    va_list args;
    va_start(args, cursor);
    WT_ITEM* item = va_arg(args, WT_ITEM*);
    item->data = c.stored_value.data();
    item->size = c.stored_value.size();
    va_end(args);
    return 0;
  }
  static int Insert(WT_CURSOR* cursor) {
    auto& c = From(cursor);
    ++c.inserts;
    if (c.write_error) return c.write_error;
    c.stored_key = c.key;
    c.stored_value = c.value;
    c.present = true;  // Mirrors the binding's overwrite=true native cursor.
    return 0;
  }
  static int Update(WT_CURSOR* cursor) {
    auto& c = From(cursor);
    ++c.updates;
    if (c.write_error) return c.write_error;
    if (!c.present || c.key != c.stored_key) return WT_NOTFOUND;
    c.stored_value = c.value;
    return 0;
  }
};
thread_local Cursor* Cursor::active = nullptr;

void CompleteRowsHaveNoPreread() {
  Cursor cursor;
  ycsbc::WTDB db;
  ycsbc::WTDBTestAccess::Bind(db, cursor.api, 1);
  const std::string key("key\0binary", 10);
  std::vector<ycsbc::DB::Field> row{{"field0", std::string("old\0value", 9)}};
  Check(db.Update("usertable", key, row) == ycsbc::DB::kOK, "initial full replacement");
  row[0].value = std::string("new\0payload", 11);
  Check(db.Update("usertable", key, row) == ycsbc::DB::kOK, "second full replacement");
  Check(cursor.inserts == 2 && cursor.searches == 0 && cursor.gets == 0 &&
        cursor.updates == 0 && cursor.resets == 0,
        "full update must issue exactly one native write and no read");
  Check(cursor.stored_key == key, "binary key changed");
  const auto decoded = ycsbc::WTDBTestAccess::Decode(db, cursor.stored_value);
  Check(decoded.size() == 1 && decoded[0].name == row[0].name && decoded[0].value == row[0].value,
        "binary replacement value changed");
}

void PartialRowsPreserveOtherFields() {
  Cursor cursor;
  ycsbc::WTDB db;
  ycsbc::WTDBTestAccess::Bind(db, cursor.api, 3);
  std::vector<ycsbc::DB::Field> full{{"field0", "zero"}, {"field1", "one"}, {"field2", "two"}};
  Check(db.Update("usertable", "key", full) == ycsbc::DB::kOK, "multi-field full write");
  Check(cursor.inserts == 1 && cursor.searches == 0 && cursor.gets == 0, "multi-field preread");
  std::vector<ycsbc::DB::Field> partial{{"field1", "replacement"}};
  Check(db.Update("usertable", "key", partial) == ycsbc::DB::kOK, "partial update");
  Check(cursor.inserts == 1 && cursor.searches == 1 && cursor.gets == 1 && cursor.updates == 1,
        "partial merge path changed");
  const auto decoded = ycsbc::WTDBTestAccess::Decode(db, cursor.stored_value);
  Check(decoded.size() == 3 && decoded[0].value == "zero" &&
        decoded[1].value == "replacement" && decoded[2].value == "two", "partial update lost fields");
  Check(db.Update("usertable", "absent", partial) == ycsbc::DB::kNotFound, "missing partial update");
  Check(cursor.resets == 2, "partial updates retained a cursor position");
}

void FailedWriteIsNotSuccess() {
  Cursor cursor;
  ycsbc::WTDB db;
  ycsbc::WTDBTestAccess::Bind(db, cursor.api, 1);
  cursor.write_error = EIO;
  std::vector<ycsbc::DB::Field> row{{"field0", "value"}};
  bool threw = false;
  try { db.Update("usertable", "key", row); } catch (const std::exception&) { threw = true; }
  Check(threw && cursor.inserts == 1 && cursor.searches == 0 && cursor.gets == 0,
        "native write failure must propagate without a preread");
}

void ReadsReleasePositionsAndRejectMalformedRows() {
  Cursor cursor;
  ycsbc::WTDB db;
  ycsbc::WTDBTestAccess::Bind(db, cursor.api, 1);
  std::vector<ycsbc::DB::Field> row{{"field0", std::string("a\0b", 3)}};
  Check(db.Update("usertable", "key", row) == ycsbc::DB::kOK, "read setup");
  const std::string valid = cursor.stored_value;
  std::vector<ycsbc::DB::Field> result;
  Check(db.Read("usertable", "key", nullptr, result) == ycsbc::DB::kOK,
        "read after overwrite");
  Check(result.size() == 1 && result[0].value == row[0].value && cursor.resets == 1,
        "read bytes or cursor reset");
  result.clear();
  Check(db.Read("usertable", "absent", nullptr, result) == ycsbc::DB::kNotFound &&
        cursor.resets == 2, "missing read retained a cursor");
  for (size_t length = 0; length < valid.size(); ++length) {
    cursor.stored_value = valid.substr(0, length);
    bool threw = false;
    const int before = cursor.resets;
    try { db.Read("usertable", "key", nullptr, result); }
    catch (const std::exception&) { threw = true; }
    Check(threw && cursor.resets == before + 1, "truncated row accepted or position leaked");
    result.clear();
  }
  cursor.stored_value = std::string(4, '\xff');
  bool threw = false;
  try { db.Read("usertable", "key", nullptr, result); }
  catch (const std::exception&) { threw = true; }
  Check(threw, "oversized field length accepted");
}
}  // namespace

int main() {
  CompleteRowsHaveNoPreread();
  PartialRowsPreserveOtherFields();
  FailedWriteIsNotSuccess();
  ReadsReleasePositionsAndRejectMalformedRows();
  std::cout << "PASS: native full-row writes, binary values, partial merge, errors, cursor reset, framing\n";
}
