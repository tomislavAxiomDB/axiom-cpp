// Range move timing: load KEYS keys into database A, export the whole range
// at a snapshot (DB::ExportRange), ingest the bundle into a fresh database B,
// count B's keys, then DeleteRange the range from A. Prints one JSON line per
// step with seconds and keys/s. Default Options except WAL off (the replication
// log would own durability). usage: range_move_bench DIR KEYS [VALUE_BYTES]
#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "range_move_live.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <time.h>

namespace {
void Ok(const axiom::Status& status, const char* what) {
    if (!status.ok()) { std::cerr << what << ": " << status.ToString() << '\n'; std::exit(1); }
}
std::string Key(uint64_t i) { char text[24]; std::snprintf(text, sizeof(text), "k%015llu", (unsigned long long)i); return text; }
double Since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
double Monotonic() {
    timespec now{}; clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec * 1e-9;
}
// end_mono (CLOCK_MONOTONIC seconds) lets a perf recording made with
// -k CLOCK_MONOTONIC be cut to each step: [end_mono - seconds, end_mono].
void Report(const char* step, double seconds, uint64_t keys) {
    std::printf("{\"step\":\"%s\",\"seconds\":%.3f,\"keys\":%llu,\"keys_per_s\":%.0f,\"end_mono\":%.6f}\n",
                step, seconds, (unsigned long long)keys, seconds > 0 ? keys / seconds : 0.0, Monotonic());
    std::fflush(stdout);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--live-destination") return range_move_live::Run(argc, argv);
    if (argc < 3) { std::cerr << "usage: range_move_bench DIR KEYS [VALUE_BYTES]\n"; return 2; }
    const std::filesystem::path root(argv[1]);
    const uint64_t keys = std::strtoull(argv[2], nullptr, 10);
    const size_t value_bytes = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 100;
    std::filesystem::create_directories(root);
    axiom::Options options; options.disable_wal = true;
    std::unique_ptr<axiom::DB> a;
    Ok(axiom::DB::Open(options, (root / "a").string(), &a), "open a");
    const std::string value(value_bytes, 'v');
    auto start = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < keys;) {
        axiom::WriteBatch batch;
        for (uint64_t end = std::min(keys, i + 1000); i < end; ++i) Ok(batch.Put(Key(i), value), "batch put");
        Ok(a->Write({}, batch), "write");
    }
    Ok(a->Flush(), "flush");
    Report("load", Since(start), keys);

    const std::string lower = Key(0), upper = Key(keys);
    axiom::ExportRangeOptions export_options; export_options.snapshot = a->GetSnapshot();
    axiom::ExternalFileInfo info;
    start = std::chrono::steady_clock::now();
    Ok(a->ExportRange(a->DefaultColumnFamily(), lower, upper, (root / "bundle").string(), export_options, &info), "export");
    Report("export", Since(start), info.point_records);

    std::unique_ptr<axiom::DB> b;
    Ok(axiom::DB::Open(options, (root / "b").string(), &b), "open b");
    start = std::chrono::steady_clock::now();
    Ok(b->IngestExternalFile((root / "bundle").string()), "ingest");
    Report("ingest", Since(start), info.point_records);

    start = std::chrono::steady_clock::now();
    uint64_t counted = 0;
    auto iterator = b->NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) ++counted;
    Ok(iterator->status(), "count");
    Report("count-destination", Since(start), counted);
    if (counted != keys) { std::cerr << "destination holds " << counted << " of " << keys << " keys\n"; return 1; }

    start = std::chrono::steady_clock::now();
    Ok(a->DeleteRange({}, lower, upper), "delete range");
    Report("delete-source-range", Since(start), keys);
    Ok(b->Close(), "close b"); Ok(a->Close(), "close a");
    return 0;
}
