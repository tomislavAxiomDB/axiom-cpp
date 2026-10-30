#pragma once
#include "research_cold_key_store.h"

namespace exactkeys::research {

inline void ColdStoreCheck(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// Caller provides a unique absolute scratch prefix on the approved filesystem.
// Every file is created O_EXCL and removed through its owning store object.
// These are small correctness fixtures, never representative benchmark settings.
inline void RunColdKeyStoreTests(const std::string& unique_path_prefix) {
    if (unique_path_prefix.empty() || unique_path_prefix.front() != '/')
        throw std::invalid_argument("cold-store self-test needs an absolute unique scratch prefix");
    {
        DiskKeyStore store(unique_path_prefix + ".basic");
        const std::string binary("a\0b\xff", 4);
        const std::string large(DiskKeyStore::kMaxKeyBytes, char(0xff));
        std::vector<std::string> keys{large, "small", binary, ""};
        store.Load(keys);
        const auto loaded = store.counters();
        ColdStoreCheck(loaded.read_ops == 0 && loaded.write_ops == 4 && loaded.sync_ops == 1,
                       "cold-store initial Load syscall accounting");
        ColdStoreCheck(loaded.write_bytes == 5 * DiskKeyStore::kPageBytes &&
                       store.file_bytes() == loaded.write_bytes, "cold-store aligned extent accounting");
        ColdStoreCheck(store.router_entries() == 4 && store.router_memory_requested() >= DiskKeyStore::kBufferBytes,
                       "cold-store routing memory accounting");
        store.ResetCounters();
        for (const auto& key : keys) ColdStoreCheck(store.Get(key), "cold-store initial exact lookup");
        ColdStoreCheck(store.counters().read_ops == 4 && store.counters().read_bytes == 5 * DiskKeyStore::kPageBytes,
                       "cold-store lookup reads complete actual records");
        ColdStoreCheck(!store.Get("absent"), "cold-store missing-key lookup");
        store.ResetCounters();
        store.Set(binary, false, 1);
        auto cost = store.counters();
        ColdStoreCheck(cost.read_ops == 1 && cost.write_ops == 1 && cost.sync_ops == 1 &&
                       cost.read_bytes == DiskKeyStore::kPageBytes && cost.write_bytes == DiskKeyStore::kPageBytes,
                       "cold-store existing delete read/write/sync costs");
        ColdStoreCheck(!store.Get(binary), "cold-store deletion remains absent");
        store.ResetCounters();
        auto actual = store.ScanPresent();
        std::vector<std::string> expected{"", "small", large};
        std::sort(expected.begin(), expected.end());
        ColdStoreCheck(actual == expected, "cold-store ScanPresent returns exact sorted current keys");
        ColdStoreCheck(store.counters().read_ops == 4 && store.counters().read_bytes == 5 * DiskKeyStore::kPageBytes,
                       "cold-store scan reads deleted and live allocated records");
        const auto previous_bytes = store.file_bytes();
        store.Set(binary, true, 2);
        ColdStoreCheck(store.file_bytes() == previous_bytes && store.Get(binary), "cold-store reinsertion reuses exact slot");
        store.ResetCounters();
        store.Set(large, false, 3);
        cost = store.counters();
        ColdStoreCheck(cost.read_bytes == 2 * DiskKeyStore::kPageBytes && cost.write_bytes == DiskKeyStore::kPageBytes &&
                       cost.sync_ops == 1, "cold-store multi-page key reads full record and changes first page only");
        store.Set(large, true, 4);
        ColdStoreCheck(store.Get(large), "cold-store maximum-length key survives header updates");
        store.Set(std::string(64, 'n'), true, 5);
        ColdStoreCheck(store.file_bytes() == previous_bytes + DiskKeyStore::kPageBytes && store.router_entries() == 5,
                       "cold-store new actual key appends one record");
        bool exclusive = false;
        try { DiskKeyStore forbidden(store.path()); }
        catch (const std::system_error&) { exclusive = true; }
        ColdStoreCheck(exclusive && store.Get(binary), "cold-store refuses an existing file without changing it");
        store.Close();
        struct stat existing {};
        ColdStoreCheck(::lstat(store.path().c_str(), &existing) == 0 && S_ISREG(existing.st_mode),
                       "cold-store Close does not remove its file");
        store.RemoveOwnedFile();
        ColdStoreCheck(::lstat(store.path().c_str(), &existing) != 0 && errno == ENOENT,
                       "cold-store explicit owned-file cleanup");
        store.RemoveOwnedFile(); // Idempotent explicit cleanup.
    }
    {
        DiskKeyStore collisions(unique_path_prefix + ".collisions", 0);
        collisions.Load({"zeta", "alpha", "beta"});
        collisions.ResetCounters();
        ColdStoreCheck(!collisions.Get("absent") && collisions.counters().read_ops == 3,
                       "cold-store forced hash collisions verify all actual candidate bytes");
        collisions.Set("beta", false, 1);
        ColdStoreCheck(collisions.Get("alpha") && !collisions.Get("beta") && collisions.Get("zeta"),
                       "cold-store collision-safe delete targets only the exact key");
        collisions.Set("gamma", true, 2);
        ColdStoreCheck(collisions.Get("gamma") && !collisions.Get("delta"),
                       "cold-store collision-safe appended key lookup");
        const std::vector<std::string> expected{"alpha", "gamma", "zeta"};
        ColdStoreCheck(collisions.ScanPresent() == expected, "cold-store collision-safe full scan");
        collisions.RemoveOwnedFile();
    }
    {
        DiskKeyStore empty(unique_path_prefix + ".empty");
        bool duplicate = false;
        try { empty.Load({"duplicate", "duplicate"}); }
        catch (const std::invalid_argument&) { duplicate = true; }
        ColdStoreCheck(duplicate && empty.file_bytes() == 0 && empty.counters().write_ops == 0,
                       "cold-store duplicate initial keys rejected before writes");
        empty.Load({});
        ColdStoreCheck(!empty.Get("") && empty.ScanPresent().empty(), "cold-store empty fixture");
        bool oversized = false;
        try { empty.Set(std::string(DiskKeyStore::kMaxKeyBytes + 1, 'x'), true, 1); }
        catch (const std::invalid_argument&) { oversized = true; }
        ColdStoreCheck(oversized && empty.file_bytes() == 0, "cold-store explicit key bound");
        empty.Set("", true, 2);
        ColdStoreCheck(empty.Get("") && empty.ScanPresent() == std::vector<std::string>{""},
                       "cold-store empty byte string is an actual distinct key");
        empty.RemoveOwnedFile();
    }
}

} // namespace exactkeys::research
