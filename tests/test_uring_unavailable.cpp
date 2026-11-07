#include "axiom/db.h"
#include "compaction_read_pipeline.h"
#include "io_account.h"
#include "uring_read.h"

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <map>
#include <stdexcept>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static bool Unavailable() { return !UringRead::Tl().ok; }
};
}

namespace {
namespace fs = std::filesystem;
using namespace axiom;
using Model = std::map<std::string, std::string>;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
Options Fixture() {
    // The established bounded correctness geometry, never a benchmark profile.
    Options result;
    result.memory_budget_bytes = 8u << 20;
    result.memtable_bytes = 256u << 10;
    result.memtable_shards = 2;
    result.adaptive_memtable_shards = false;
    result.flush_threads = result.compaction_threads = 2;
    result.k_l0 = result.k_general = 2;
    result.routing_bits = 12;
    return result;
}
std::string Key(unsigned number) {
    std::string result("key/", 4);
    result += static_cast<char>(number >> 8);
    result += static_cast<char>(number);
    return result;
}
std::string Value(unsigned generation, unsigned number) {
    std::string result(1024, '\0');
    for (size_t i = 0; i < result.size(); ++i)
        result[i] = static_cast<char>((i * 17 + number * 31 + generation) % 251);
    return result;
}
void DenySetup(int denied_errno) {
#if defined(__x86_64__)
    constexpr uint32_t architecture = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr uint32_t architecture = AUDIT_ARCH_AARCH64;
#else
#error "Add the host audit architecture before qualifying io_uring seccomp fallback"
#endif
    // Install before creating any DB workers: every descendant thread inherits
    // this real kernel denial. Neither liburing nor the engine is mocked.
    const sock_filter instructions[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, architecture, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_setup, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | static_cast<uint32_t>(denied_errno)),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    sock_fprog program{static_cast<unsigned short>(sizeof(instructions) / sizeof(instructions[0])),
                       const_cast<sock_filter*>(instructions)};
    Require(::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0, "cannot set no_new_privs for seccomp fixture");
    Require(::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0, "cannot install io_uring_setup denial");
    io_uring_params params{};
    errno = 0;
    const auto ring = ::syscall(__NR_io_uring_setup, 2u, &params);
    if (ring >= 0) ::close(static_cast<int>(ring));
    Require(ring == -1 && errno == denied_errno, "kernel did not enforce the requested io_uring_setup errno");
}
uint64_t Grants(IoAccount::Class kind) {
    return IoScheduler::Instance().GetStats().classes[static_cast<size_t>(kind)].grants;
}
void Verify(DB& db, const Model& model, const ReadOptions& read = {}) {
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value;
        Ok(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "point fallback returned wrong bytes");
    }
    std::array<std::string, 4> keys{model.begin()->first, model.rbegin()->first, "missing", model.begin()->first};
    std::array<Slice, 4> slices{keys[0], keys[1], keys[2], keys[3]};
    std::array<std::vector<uint8_t>, 4> values;
    std::array<Status, 4> statuses;
    Ok(db.MultiGet(read, slices.data(), slices.size(), values.data(), statuses.data()));
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto found = model.find(keys[i]);
        if (found == model.end()) Require(statuses[i].IsNotFound(), "MultiGet fallback lost missing-key status");
        else {
            Ok(statuses[i]);
            Require(std::string(values[i].begin(), values[i].end()) == found->second, "MultiGet fallback changed bytes/order");
        }
    }
    auto iterator = db.NewIterator(read);
    iterator->SeekToFirst();
    for (const auto& [key, expected] : model) {
        Require(iterator->Valid() && iterator->key().ToString() == key && iterator->value().ToString() == expected,
                "forward fallback scan mismatch");
        iterator->Next();
    }
    Require(!iterator->Valid(), "forward fallback scan returned extra rows");
    Ok(iterator->status());
    iterator->SeekToLast();
    for (auto entry = model.rbegin(); entry != model.rend(); ++entry) {
        Require(iterator->Valid() && iterator->key().ToString() == entry->first && iterator->value().ToString() == entry->second,
                "reverse fallback scan mismatch");
        iterator->Prev();
    }
    Require(!iterator->Valid(), "reverse fallback scan returned extra rows");
    Ok(iterator->status());
}
void Lifecycle(const fs::path& directory, int denied_errno) {
    // Explicit test coverage switches, not a deployment or benchmark tuning
    // change. Ring use is requested, then rejected by the actual kernel filter.
    Require(::setenv("AXIOM_URING_READ", "1", 1) == 0 && ::setenv("AXIOM_SCAN_URING", "1", 1) == 0,
            "cannot select ring-requesting correctness arm");
    DenySetup(denied_errno);
    Require(UringRead::Enabled() && UringRead::BatchEnabled() && UringReadTestPeer::Unavailable(),
            "foreground ring did not attempt and reject setup");
    const auto options = Fixture();
    CompactionReadPipeline pipeline(options.compaction_threads * options.k_general);
    Require(!pipeline.available(), "compaction ring did not reject unavailable setup");
    const auto compact_before = Grants(IoAccount::kCompactRead);
    const auto flush_before = Grants(IoAccount::kFlushWrite);
    const auto compact_write_before = Grants(IoAccount::kCompactWrite);
    const auto get_before = Grants(IoAccount::kGetRead);
    const auto scan_before = Grants(IoAccount::kScanRead);
    std::unique_ptr<DB> db;
    Ok(DB::Open(options, directory.string(), &db));
    Model original, current;
    for (unsigned key = 0; key < 256; ++key) {
        current[Key(key)] = Value(0, key);
        Ok(db->Put({}, Key(key), current.at(Key(key))));
    }
    Ok(db->Flush());
    original = current;
    ReadOptions pinned; pinned.snapshot = db->GetSnapshot();
    for (unsigned generation = 1; generation <= 2; ++generation) {
        for (unsigned key = 0; key < 256; ++key) {
            if (generation == 2 && key % 3 == 0) {
                Ok(db->Delete({}, Key(key))); current.erase(Key(key));
            } else {
                current[Key(key)] = Value(generation, key);
                Ok(db->Put({}, Key(key), current.at(Key(key))));
            }
        }
        Ok(db->Flush());
    }
    Ok(db->CompactRange());
    Require(Grants(IoAccount::kCompactRead) > compact_before &&
            Grants(IoAccount::kFlushWrite) > flush_before &&
            Grants(IoAccount::kCompactWrite) > compact_write_before,
            "fixture did not execute real flush and compaction read/write I/O");
    Verify(*db, original, pinned);
    Verify(*db, current);

    WriteOptions writes; writes.sync = true;
    std::unique_ptr<Transaction> transaction;
    Ok(db->BeginTransaction(writes, {}, &transaction));
    std::vector<uint8_t> bytes;
    Ok(transaction->Get(Key(10), &bytes));
    Require(std::string(bytes.begin(), bytes.end()) == current.at(Key(10)), "transaction snapshot fallback read changed");
    Ok(transaction->Put(Key(10), "transaction-committed"));
    Ok(transaction->Delete(Key(11)));
    auto private_iterator = transaction->NewIterator(); private_iterator->Seek(Key(10));
    Require(private_iterator->Valid() && private_iterator->key().ToString() == Key(10) &&
            private_iterator->value().ToString() == "transaction-committed", "transaction private iterator mismatch");
    private_iterator.reset();
    Ok(transaction->Commit()); transaction.reset();
    current[Key(10)] = "transaction-committed"; current.erase(Key(11));
    TransactionOptions pessimistic; pessimistic.mode = TransactionOptions::Mode::kPessimistic;
    Ok(db->BeginTransaction(writes, pessimistic, &transaction));
    Ok(transaction->GetForUpdate(Key(13), &bytes));
    Ok(transaction->Put(Key(13), "must-rollback"));
    Ok(transaction->Rollback()); transaction.reset();
    Ok(db->DeleteRange(writes, Key(80), Key(120)));
    for (unsigned key = 80; key < 120; ++key) current.erase(Key(key));
    Ok(db->SyncWAL());
    Ok(db->Flush());
    Verify(*db, original, pinned);
    pinned = {};
    Ok(db->CompactRange());
    Verify(*db, current);
    Ok(db->Close()); db.reset();
    Ok(DB::Open(options, directory.string(), &db));
    Verify(*db, current);
    Ok(db->SyncWAL());
    Ok(db->Close()); db.reset();
    // Require real disk witnesses across the lifecycle, while allowing later
    // repeated verification to hit the engine's unchanged cache policy.
    Require(Grants(IoAccount::kGetRead) > get_before && Grants(IoAccount::kScanRead) > scan_before,
            "fallback verification did not exercise actual point and scan disk reads");
    const auto settled = IoScheduler::Instance().GetStats();
    for (const auto& counters : settled.classes)
        Require(counters.inflight == 0 && counters.queued == 0, "fallback close left an owned I/O request");
    std::cout << "PASS io_uring_setup errno=" << denied_errno
              << " compaction_reads=" << Grants(IoAccount::kCompactRead) - compact_before
              << " flush_writes=" << Grants(IoAccount::kFlushWrite) - flush_before
              << " compaction_writes=" << Grants(IoAccount::kCompactWrite) - compact_write_before
              << " point_reads=" << Grants(IoAccount::kGetRead)
              << " scan_reads=" << Grants(IoAccount::kScanRead) << std::endl;
}
}

int main() {
    char pattern[] = "/tmp/axiom-uring-unavailable-XXXXXX";
    const auto* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        for (const auto denied_errno : {EPERM, ENOSYS}) {
            std::cout.flush();
            const auto child = fork();
            Require(child >= 0, "cannot fork isolated seccomp fixture");
            if (!child) {
                ::alarm(120);
                try { Lifecycle(root / std::to_string(denied_errno), denied_errno); ::_exit(0); }
                catch (const std::exception& error) {
                    std::cerr << "FAIL denied errno=" << denied_errno << ' ' << error.what() << std::endl;
                    ::_exit(2);
                }
            }
            int status = 0;
            Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                    "unavailable-uring child failed, signaled or timed out");
        }
        fs::remove_all(root);
        std::cout << "PASS actual seccomp EPERM/ENOSYS fallback: disk reads, compaction, snapshots, transactions, scans and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
