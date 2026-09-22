#include "bftree_db.h"
#include "bftree_ffi.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using DB = ycsbc::DB;
constexpr unsigned clients = 96;
size_t field_payload_bytes = 120;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void CheckReservation(const std::string& path, uint64_t bytes, uint64_t buffer_bytes) {
  if (!bytes) return;
  Check(std::filesystem::file_size(path) == bytes,
        "native allocator appended beyond the reserved file instead of using its prefix");
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  Check(fd >= 0, "reservation inspection open failed");
  struct Close { int fd; ~Close() { close(fd); } } close_fd{fd};
  struct stat info{};
  Check(fstat(fd, &info) == 0 && static_cast<uint64_t>(info.st_blocks) * 512 >= bytes,
        "reservation is sparse or incomplete");
  const off_t first_data = lseek(fd, 0, SEEK_DATA);
  Check(first_data >= 0 && static_cast<uint64_t>(first_data) < buffer_bytes, "native allocations skipped the reserved prefix");
  uint64_t written = 0;
  for (off_t data = first_data; data >= 0;) {
    const off_t hole = lseek(fd, data, SEEK_HOLE);
    Check(hole > data, "invalid written extent");
    written += static_cast<uint64_t>(hole - data);
    data = lseek(fd, hole, SEEK_DATA);
    Check(data >= 0 || errno == ENXIO, "written extent inspection failed");
  }
  Check(written > buffer_bytes, "fixture did not write more than its buffer capacity");
  std::cout << "BFTREE_GATE preallocation=PASS bytes=" << bytes
            << " first_data=" << first_data << " written_bytes=" << written << std::endl;
}
void CheckDescriptors(const std::string& path, bool wal_direct, bool wal_enabled) {
  unsigned found = 0;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    const auto target = std::filesystem::read_symlink(entry.path()).string();
    if (target != path && target != path + ".wal") continue;
    Check(wal_enabled || target != path + ".wal", "disabled WAL descriptor exists");
    const auto fd = std::stoi(entry.path().filename().string());
    const auto flags = fcntl(fd, F_GETFL);
    Check(flags >= 0, "descriptor flags unavailable");
    Check(bool(flags & O_DIRECT) == (target == path || wal_direct), "data/WAL backend mismatch");
    ++found;
  }
  Check(found == (wal_enabled ? 2u : 1u), "missing/duplicate data/WAL descriptors");
}
uint64_t KeyNumber(uint64_t i) { return (i + 1) * 11400714819323198485ULL; }
std::string Key(uint64_t n) {
  std::string s(8, '\0');
  for (int i = 0; i < 8; ++i) s[i] = static_cast<char>(n >> (56 - i * 8));
  return s;
}
std::string Value(uint64_t n, bool updated) {
  std::string value(field_payload_bytes, '\0');
  for (size_t i = 0; i < value.size(); ++i)
    value[i] = static_cast<char>((n >> (8 * (i % 8))) ^ (i * 17) ^ (updated ? 0xa5 : 0));
  return value;
}
std::string Row(uint64_t n, bool updated) {
  const uint32_t name = 6, length = static_cast<uint32_t>(field_payload_bytes);
  std::string row(reinterpret_cast<const char*>(&name), 4);
  row += "field0";
  row.append(reinterpret_cast<const char*>(&length), 4);
  row += Value(n, updated);
  return row;
}
template<class F> void Parallel(F function) {
  std::vector<std::thread> threads;
  std::mutex mutex;
  std::exception_ptr error;
  for (unsigned t = 0; t < clients; ++t) threads.emplace_back([&, t] {
    try { function(t); }
    catch (...) { std::lock_guard lock(mutex); if (!error) error = std::current_exception(); }
  });
  for (auto& t : threads) t.join();
  if (error) std::rethrow_exception(error);
}

int main(int argc, char** argv) {
  try {
    Check(argc == 5 || argc == 7 || argc == 8 || argc == 9 || argc == 10 || argc == 11 || argc == 12 || argc == 13,
          "usage: test_bftree_runtime create|create_no_snapshot|recover DB_PATH RECORDS Std|StdDirect [MIN_RECORD MAX_RECORD [PAGE_BYTES [DATA_BACKEND [PAIR_BYTES [WAL_ENABLED [PREALLOCATE_BYTES [BUFFER_BYTES]]]]]]]");
    const std::string mode = argv[1], path = argv[2];
    const std::string wal_backend = argv[4];
    const std::string min_record = argc >= 7 ? argv[5] : "4";
    const std::string max_record = argc >= 7 ? argv[6] : "2048";
    const std::string page_bytes = argc >= 8 ? argv[7] : "16384";
    const std::string data_backend = argc >= 9 ? argv[8] : "StdDirect";
    if (argc >= 10) Check(std::string(argv[9]) == "32" || std::string(argv[9]) == "142", "invalid pair size");
    const bool diagnostic_small = argc >= 10 && std::string(argv[9]) == "32";
    if (diagnostic_small) {
      field_payload_bytes = 10;
    }
    if (argc >= 11) Check(std::string(argv[10]) == "true" || std::string(argv[10]) == "false", "invalid WAL policy");
    const bool wal_enabled = argc < 11 || std::string(argv[10]) == "true";
    const uint64_t preallocate_bytes = argc >= 12 ? std::stoull(argv[11]) : 0;
    const uint64_t buffer_bytes = argc >= 13 ? std::stoull(argv[12]) : 33554432;
    Check(buffer_bytes <= 67108864, "bounded correctness buffer required");
    Check(wal_backend == "Std" || wal_backend == "StdDirect", "invalid WAL backend");
    const uint64_t count = std::stoull(argv[3]);
    Check(count >= clients && count <= 2000000, "bounded correctness fixture required");
    if (mode == "recover") {
      auto* tree = bft_recover_snapshot((path + ".snapshot").c_str());
      Check(tree != nullptr, "snapshot open");
      Parallel([&](unsigned thread) {
        uint8_t value[4096];
        for (uint64_t i = thread; i < count; i += clients) {
          const auto key = Key(KeyNumber(i));
          size_t length = 0;
          const auto code = bft_get(tree, reinterpret_cast<const uint8_t*>(key.data()), 8,
                                   value, sizeof(value), &length);
          if (i % 17 == 0) Check(code == 1, "snapshot deleted key returned");
          else {
            const auto expected = Row(KeyNumber(i), i % 7 == 0);
            Check(code == 0 && length == expected.size() &&
                  std::memcmp(value, expected.data(), length) == 0, "snapshot byte mismatch");
          }
        }
      });
      bft_close(tree);
      std::cout << "BFTREE_GATE snapshot_reopen=PASS records=" << count << std::endl;
      return 0;
    }
    Check(mode == "create" || mode == "create_no_snapshot", "unknown mode");
    const bool final_snapshot = mode == "create";
    ycsbc::utils::Properties props;
    for (const auto& p : std::vector<std::pair<std::string, std::string>>{
        {"keyencoding", "uint64be"}, {"fieldcount", "1"}, {"fieldlength", std::to_string(field_payload_bytes)},
        {"writeallfields", "true"}, {"bftree.path", path},
        {"bftree.buffer_bytes", std::to_string(buffer_bytes)}, {"bftree.page_bytes", page_bytes},
        {"bftree.wal_segment_bytes", "32768"}, {"bftree.wal_flush_us", "10"},
        {"bftree.wal_backend", wal_backend},
        {"bftree.wal_enabled", wal_enabled ? "true" : "false"},
        {"bftree.preallocate_bytes", std::to_string(preallocate_bytes)},
        {"bftree.data_backend", data_backend},
        {"bftree.min_record_bytes", min_record}, {"bftree.max_record_bytes", max_record},
        {"bftree.snapshot_on_close", final_snapshot ? "true" : "false"}})
      props.SetProperty(p.first, p.second);
    if (diagnostic_small) props.SetProperty("bftree.diagnostic_pair_bytes", "32");
    std::vector<std::unique_ptr<ycsbc::BfTreeDB>> handles;
    for (unsigned t = 0; t < clients; ++t) {
      handles.emplace_back(std::make_unique<ycsbc::BfTreeDB>());
      handles.back()->SetProps(&props);
    }
    handles[0]->ValidateConfiguration();
    auto invalid_props = props;
    invalid_props.SetProperty("bftree.wal_backend", "not-a-backend");
    ycsbc::BfTreeDB invalid;
    invalid.SetProps(&invalid_props);
    bool rejected = false;
    try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "invalid WAL backend was accepted");
    for (const auto* capacity : {"0", "1048575", "3145729", "18446744073709547520"}) {
      invalid_props = props;
      invalid_props.SetProperty("bftree.buffer_bytes", capacity);
      rejected = false;
      try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "invalid buffer capacity was accepted");
    }
    for (const auto* capacity : {"3145728", "50331648", "238236467200", "238370684928"}) {
      invalid_props = props;
      invalid_props.SetProperty("bftree.buffer_bytes", capacity);
      invalid.ValidateConfiguration(); // Configuration only: do not allocate the large budgets.
    }
    invalid_props = props;
    invalid_props.SetProperty("bftree.wal_enabled", "not-a-boolean");
    rejected = false;
    try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "invalid WAL policy was accepted");
    invalid_props = props;
    invalid_props.SetProperty("bftree.data_backend", "Std");
    rejected = false;
    try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "buffered data backend was accepted");
    invalid_props = props;
    invalid_props.SetProperty("bftree.snapshot_on_close", "not-a-boolean");
    rejected = false;
    try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "invalid final snapshot policy was accepted");
    invalid_props = props;
    invalid_props.SetProperty("bftree.diagnostic_pair_bytes", "33");
    rejected = false;
    try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "unsupported diagnostic record profile accepted");
    invalid_props = props;
    invalid_props.SetProperty("fieldlength", diagnostic_small ? "120" : "10");
    rejected = false;
    try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "unmarked or mismatched field-length change accepted");
    for (const auto& bad : std::vector<std::pair<std::string, std::string>>{
        {"bftree.min_record_bytes", "3"}, {"bftree.min_record_bytes", "143"},
        {"bftree.max_record_bytes", "141"}, {"bftree.max_record_bytes", "2049"},
        {"bftree.preallocate_bytes", "-1"}, {"bftree.preallocate_bytes", "1"},
        {"bftree.preallocate_bytes", "4096"},
        {"bftree.preallocate_bytes", "9223372036854775808"}}) {
      invalid_props = props;
      invalid_props.SetProperty(bad.first, bad.second);
      rejected = false;
      try { invalid.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "invalid record-size or preallocation bound was accepted");
    }
    std::cout << "BFTREE_GATE_PHASE insert records=" << count << " clients=96" << std::endl;
    Parallel([&](unsigned t) {
      auto& db = *handles[t];
      db.Init();
      for (uint64_t i = t; i < count; i += clients) {
        const auto n = KeyNumber(i);
        std::vector<DB::Field> value{{"field0", Value(n, false)}};
        Check(db.Insert("usertable", Key(n), value) == DB::kOK, "insert failed");
      }
    });
    std::cout << "BFTREE_GATE_PHASE update_delete" << std::endl;
    CheckReservation(path, preallocate_bytes, buffer_bytes);
    CheckDescriptors(path, wal_backend == "StdDirect", wal_enabled);
    std::cout << "BFTREE_GATE backend_descriptors=PASS wal=" << (wal_enabled ? wal_backend : "disabled") << std::endl;
    {
      auto conflicting = props;
      conflicting.SetProperty("bftree.preallocate_bytes", std::to_string(preallocate_bytes ? 0 : 536870912));
      ycsbc::BfTreeDB other;
      other.SetProps(&conflicting);
      rejected = false;
      try { other.Init(); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "conflicting shared preallocation policy accepted");
      if (preallocate_bytes) Check(std::filesystem::file_size(path) == preallocate_bytes,
                                  "conflicting policy changed the reserved file");
    }
    {
      auto conflicting = props;
      conflicting.SetProperty("bftree.wal_enabled", wal_enabled ? "false" : "true");
      ycsbc::BfTreeDB other;
      other.SetProps(&conflicting);
      rejected = false;
      try { other.Init(); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "conflicting shared WAL policy accepted");
    }
    {
      auto conflicting = props;
      conflicting.SetProperty("bftree.snapshot_on_close", final_snapshot ? "false" : "true");
      ycsbc::BfTreeDB other;
      other.SetProps(&conflicting);
      rejected = false;
      try { other.Init(); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "conflicting shared final snapshot policy accepted");
    }
    {
      auto conflicting = props;
      const std::string other_minimum = page_bytes == "32768" ? "8" : "4";
      conflicting.SetProperty("bftree.min_record_bytes", min_record == other_minimum ?
                               (diagnostic_small ? "32" : "142") : other_minimum);
      ycsbc::BfTreeDB other;
      other.SetProps(&conflicting);
      rejected = false;
      try { other.Init(); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "conflicting shared record-size bounds accepted");
    }
    // New OS threads deliberately exercise the same load-to-workload handoff.
    Parallel([&](unsigned t) {
      auto& db = *handles[t];
      for (uint64_t i = t; i < count; i += clients) {
        const auto n = KeyNumber(i);
        if (i % 17 == 0) Check(db.Delete("usertable", Key(n)) == DB::kOK, "delete failed");
        else if (i % 7 == 0) {
          std::vector<DB::Field> value{{"field0", Value(n, true)}};
          Check(db.Update("usertable", Key(n), value) == DB::kOK, "update failed");
        }
      }
    });
    std::cout << "BFTREE_GATE_PHASE full_readback" << std::endl;
    Parallel([&](unsigned t) {
      auto& db = *handles[t];
      for (uint64_t i = t; i < count; i += clients) {
        std::vector<DB::Field> result;
        const auto n = KeyNumber(i);
        const auto status = db.Read("usertable", Key(n), nullptr, result);
        if (i % 17 == 0) Check(status == DB::kNotFound, "deleted record returned");
        else Check(status == DB::kOK && result.size() == 1 && result[0].name == "field0" &&
                   result[0].value == Value(n, i % 7 == 0), "full readback mismatch");
      }
    });
    std::vector<std::pair<uint64_t, bool>> live;
    for (uint64_t i = 0; i < count; ++i) if (i % 17 != 0)
      live.emplace_back(KeyNumber(i), i % 7 == 0);
    std::sort(live.begin(), live.end());
    std::cout << "BFTREE_GATE_PHASE scans" << std::endl;
    Parallel([&](unsigned t) {
      for (size_t start = t; start < live.size(); start += 9600) {
        std::vector<std::vector<DB::Field>> result;
        Check(handles[t]->Scan("usertable", Key(live[start].first), 100, nullptr, result) == DB::kOK,
              "scan failed");
        const auto expected = std::min<size_t>(100, live.size() - start);
        Check(result.size() == expected, "scan count");
        for (size_t j = 0; j < expected; ++j)
          Check(result[j].size() == 1 && result[j][0].value ==
                Value(live[start + j].first, live[start + j].second), "scan order/bytes");
      }
    });
    std::vector<std::vector<DB::Field>> end;
    Check(handles[0]->Scan("usertable", Key(UINT64_MAX), 100, nullptr, end) == DB::kOK && end.empty(),
          "scan past end");
    std::vector<std::string> no_fields{"not-a-field"};
    std::vector<DB::Field> projected;
    Check(handles[0]->Read("usertable", Key(live.front().first), &no_fields, projected) == DB::kOK &&
          projected.empty(), "projection");
    for (auto& h : handles) h->Cleanup();
    CheckReservation(path, preallocate_bytes, buffer_bytes);
    Check(std::filesystem::file_size(path) > buffer_bytes, "fixture did not exceed buffer capacity");
    if (wal_enabled) Check(std::filesystem::file_size(path + ".wal") > 0, "WAL disappeared during close");
    else Check(!std::filesystem::exists(path + ".wal"), "disabled WAL file exists");
    if (final_snapshot) {
      Check(std::filesystem::file_size(path + ".snapshot") > 0, "missing snapshot");
      std::cout << "BFTREE_GATE fresh_crud_scan_snapshot=PASS records=" << count << std::endl;
    } else {
      Check(!std::filesystem::exists(path + ".snapshot"), "unrequested final snapshot created");
      std::cout << "BFTREE_GATE fresh_crud_scan_no_snapshot=PASS records=" << count << std::endl;
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "BFTREE_GATE_FAILED " << error.what() << std::endl;
    return 1;
  }
}
