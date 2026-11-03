// Restart timing. `load DIR KEYS [VALUE_BYTES]` writes KEYS keys with default
// Options (WAL off), flushes and closes. `reopen DIR` opens the same database,
// reports the open time, and closes without writing, so successive reopens by
// different binaries replay the same runs. The engine's own [trl-replay*]
// lines on stderr break the open down. One JSON line per step on stdout.
#include "axiom/db.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace {
void Ok(const axiom::Status& status, const char* what) {
    if (!status.ok()) { std::cerr << what << ": " << status.ToString() << '\n'; std::exit(1); }
}
std::string Key(uint64_t i) { char text[24]; std::snprintf(text, sizeof(text), "k%015llu", (unsigned long long)i); return text; }
double Since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3 || (std::strcmp(argv[1], "load") == 0 && argc < 4)) {
        std::cerr << "usage: reopen_bench load DIR KEYS [VALUE_BYTES] | reopen DIR\n";
        return 2;
    }
    axiom::Options options; options.disable_wal = true;
    std::unique_ptr<axiom::DB> db;
    if (std::strcmp(argv[1], "load") == 0) {
        const uint64_t keys = std::strtoull(argv[3], nullptr, 10);
        const size_t value_bytes = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 100;
        Ok(axiom::DB::Open(options, argv[2], &db), "open");
        const std::string value(value_bytes, 'v');
        const auto start = std::chrono::steady_clock::now();
        for (uint64_t i = 0; i < keys;) {
            axiom::WriteBatch batch;
            for (uint64_t end = std::min(keys, i + 1000); i < end; ++i) Ok(batch.Put(Key(i), value), "batch put");
            Ok(db->Write({}, batch), "write");
        }
        Ok(db->Flush(), "flush");
        const double loaded = Since(start);
        const auto closing = std::chrono::steady_clock::now();
        Ok(db->Close(), "close");
        std::printf("{\"step\":\"load\",\"keys\":%llu,\"seconds\":%.3f,\"close_seconds\":%.3f}\n",
                    (unsigned long long)keys, loaded, Since(closing));
        return 0;
    }
    if (std::strcmp(argv[1], "reopen") != 0) { std::cerr << "unknown mode\n"; return 2; }
    options.create_if_missing = false;
    const auto start = std::chrono::steady_clock::now();
    Ok(axiom::DB::Open(options, argv[2], &db), "open");
    const double opened = Since(start);
    const auto closing = std::chrono::steady_clock::now();
    Ok(db->Close(), "close");
    std::printf("{\"step\":\"reopen\",\"open_seconds\":%.3f,\"close_seconds\":%.3f}\n", opened, Since(closing));
    return 0;
}
