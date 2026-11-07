// Acknowledged data must survive actual SST-page loss during Flush or compaction. The
// existing small pool stores all logical files in one already-existing physical
// file, so the overlay also observes the real pool catalog publication.
#include "support/model_fixture.h"
#include "support/power_loss_overlay.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <thread>

namespace {
std::vector<std::string> Keys(bool compact) {
    return compact ? std::vector<std::string>{"anchor", "deleted", "merged", "range-a", "range-b"}
                   : std::vector<std::string>{"anchor"};
}
Json Initial(bool compact = false) {
    Json changes = Json::array();
    for (size_t family = 0; family < 3; ++family)
        for (const auto& key : Keys(compact))
            changes.push_back({{"kind", "put"}, {"family", family}, {"key", Hex(key)},
                {"value", Hex(std::string(12000, char('a' + family)))}});
    return {{"op", "batch"}, {"sync", true}, {"changes", changes}};
}
Json Latest() {
    Json changes = Json::array();
    for (size_t family = 0; family < 3; ++family) {
        changes.push_back({{"kind", "delete"}, {"family", family}, {"key", Hex("deleted")}});
        changes.push_back({{"kind", "merge"}, {"family", family}, {"key", Hex("merged")}, {"value", Hex("tail")}});
        changes.push_back({{"kind", "range"}, {"family", family}, {"key", Hex("range-a")}, {"end", Hex("range-z")}});
        for (const auto* key : {"anchor", "range-b"})
            changes.push_back({{"kind", "put"}, {"family", family}, {"key", Hex(key)},
                {"value", Hex(std::string(12000, char('x' + family)))}});
    }
    return {{"op", "batch"}, {"sync", true}, {"changes", changes}};
}
void Expected(Harness& h, bool compact) {
    const auto initial = Initial(compact);
    for (const auto& change : initial.at("changes")) Apply(h.model[change.at("family")], change);
    if (compact) {
        const auto latest = Latest();
        for (const auto& change : latest.at("changes")) Apply(h.model[change.at("family")], change);
    }
}
void Child(const std::filesystem::path& root, const std::string& mode, int ack, int receipt,
           bool compact, unsigned boundary) {
    try {
        if (compact) {
            // Close before arming: every original value/change is already in
            // durable SSTs and the reopened active memtable is empty. The only
            // post-arm data writer is compaction, not an implicit data Flush.
            Harness original(root, true, true, 1, Keys(true));
            original.Run(Initial(true)); original.Run(Latest());
            Ok(original.db->Flush());
            original.families = {}; Ok(original.db->Close());
            original.db.reset(); original.mount.reset();
        }
        Harness h(root, true, true, 1, Keys(compact), compact);
        if (compact) { Expected(h, true); h.CheckAll(); }
        else { h.Run(Initial()); Ok(h.db->SyncWAL()); }
        const char committed = 'A';
        Require(::write(ack, &committed, 1) == 1, "initial acknowledgement failed");
        power_loss::Arm(root, mode, boundary, 1, receipt, true);
        if (compact) Ok(h.db->CompactRange());
        else Ok(h.db->Flush());
        ::_exit(88); // Missing data-loss injection is a test failure.
    } catch (const std::exception& error) {
        std::cerr << "flush loss child: " << error.what() << std::endl; ::_exit(89);
    }
}
void Verify(const std::filesystem::path& root, bool compact) {
    Harness h(root, true, true, 1, Keys(compact), true);
    Expected(h, compact);
    h.CheckAll();
    std::vector<axiom::ColumnFamilyDescriptor> families;
    Ok(h.db->ListColumnFamilies(&families));
    Require(families.size() == 3, "flush recovery changed acknowledged family count");
    h.families = {}; Ok(h.db->Close()); h.db.reset(); h.mount.reset();
}
}

int main(int argc, char** argv) {
    std::filesystem::path root; pid_t child = -1; bool reaped = false, owned_root = false;
    try {
        Require(argc == 3 || argc == 5,
            "usage: test_flush_power_loss FRESH_ROOT drop|subset|tear [flush|compaction DIRTY_DATA_SYNC]");
        root = argv[1]; const std::string mode = argv[2];
        const std::string operation = argc == 5 ? argv[3] : "flush";
        const unsigned boundary = argc == 5 ? std::stoul(argv[4]) : 1;
        const bool compact = operation == "compaction";
        Require(operation == "flush" || compact, "invalid operation");
        Require(boundary == 1 || boundary == 2, "invalid data sync boundary");
        Require(mode == "drop" || mode == "subset" || mode == "tear", "invalid loss mode");
        Require(!std::filesystem::exists(root), "output root must be fresh");
        std::filesystem::create_directories(root); owned_root = true;
        Save(root / "trace.json", {{"initial", Initial(compact)}, {"latest", compact ? Latest() : Json()},
            {"mode", mode}, {"operation", operation}, {"dirty_data_sync", boundary},
            {"boundary", "dirty sync with pending SST data"}});
        int pipefd[2]; Require(::pipe(pipefd) == 0, "acknowledgement pipe failed");
        const int receipt = ::open((root / "injection.json").c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
        Require(receipt >= 0, "receipt open failed");
        child = ::fork(); Require(child >= 0, "fork failed");
        if (!child) { ::close(pipefd[0]); Child(root, mode, pipefd[1], receipt, compact, boundary); }
        ::close(pipefd[1]); ::close(receipt);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        int status = 0;
        for (;;) {
            const auto got = ::waitpid(child, &status, WNOHANG);
            if (got == child) { reaped = true; break; }
            if (got < 0 && errno == EINTR) continue;
            Require(got == 0 && std::chrono::steady_clock::now() < deadline, "flush child wait failed or timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Require(WIFEXITED(status) && WEXITSTATUS(status) == 86,
            "flush child did not inject SST loss; status=" + std::to_string(status));
        char ack = 0; Require(::read(pipefd[0], &ack, 1) == 1 && ack == 'A', "initial state was not acknowledged");
        ::close(pipefd[0]);
        Json injection; std::ifstream(root / "injection.json") >> injection;
        Require(injection.at("state") == "INJECTED" && injection.at("restored_data_pages").get<size_t>() > 0,
            "no actual SST data loss evidence");
        Verify(root, compact); Verify(root, compact);
        Save(root / "result.json", {{"state", "PASS"}, {"mode", mode}, {"injection", injection},
            {"operation", operation}, {"dirty_data_sync", boundary},
            {"scope", compact ? "Pool-file compaction SST-page loss after durable source close/reopen; acknowledged puts/deletes/merge/range-delete/reinsert across three families and second reopen. Selected output syncs only."
                              : "Pool-file Flush SST-page loss before successful sync; all acknowledged values, namespaces and second reopen. Selected output sync only."}});
        std::cout << "PASS " << operation << " SST loss " << mode << " boundary=" << boundary << std::endl; return 0;
    } catch (const std::exception& error) {
        if (child > 0 && !reaped) { ::kill(child, SIGKILL); int status; while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {} }
        if (owned_root) Save(root / "failure.json", {{"state", "FAILED"}, {"error", error.what()}});
        std::cerr << "FAIL flush loss: " << error.what() << std::endl; return 1;
    }
}
