// Pool-backed registry publication under physical page loss. Logical file
// creation/rename is persisted in the existing physical pool catalog, so the
// qualified physical overlay can exercise it without a filesystem-name model.
#include "support/model_fixture.h"
#include "support/power_loss_overlay.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <thread>

namespace {
constexpr uint32_t victim_id = 3;
const std::string victim_value(12000, 'v');
Json Initial() {
    Json changes = Json::array();
    for (size_t family = 0; family < 3; ++family)
        changes.push_back({{"kind", "put"}, {"family", family}, {"key", Hex("anchor")},
            {"value", Hex(std::string(12000, char('a' + family)))}});
    return {{"op", "batch"}, {"sync", true}, {"changes", changes}};
}
void Child(const std::filesystem::path& root, const std::string& program,
           const std::string& mode, unsigned boundary, uint64_t seed, int ack, int receipt) {
    try {
        Harness h(root, true, true, 1, {"anchor"});
        h.Run(Initial());
        std::unique_ptr<axiom::ColumnFamilyHandle> victim;
        if (program == "drop") {
            Ok(h.db->CreateColumnFamily("victim", {}, &victim));
            Require(victim->id() == victim_id, "unexpected initial family identity");
            axiom::WriteOptions sync; sync.sync = true;
            Ok(h.db->Put(sync, *victim, "anchor", victim_value));
        }
        Ok(h.db->SyncWAL());
        const char committed = 'A';
        Require(::write(ack, &committed, 1) == 1, "initial acknowledgement failed");
        power_loss::Arm(root, mode, boundary, seed, receipt);
        if (program == "create") Ok(h.db->CreateColumnFamily("victim", {}, &victim));
        else Ok(h.db->DropColumnFamily(*victim));
        ::_exit(88); // An injection that was not reached cannot qualify.
    } catch (const std::exception& error) {
        std::cerr << "registry loss child: " << error.what() << std::endl;
        ::_exit(89);
    }
}
bool Verify(Harness& h, const std::string& program) {
    const auto initial = Initial();
    for (const auto& change : initial.at("changes")) Apply(h.model[change.at("family")], change);
    h.CheckAll();
    std::vector<axiom::ColumnFamilyDescriptor> descriptors;
    Ok(h.db->ListColumnFamilies(&descriptors));
    std::map<std::string, uint32_t> names;
    for (const auto& descriptor : descriptors)
        Require(names.emplace(descriptor.name, descriptor.id).second, "duplicate recovered family name");
    auto expected = std::map<std::string, uint32_t>{{"default", 0}, {"alpha", 1}, {"beta", 2}};
    const bool present = names.count("victim") != 0;
    if (present) expected.emplace("victim", victim_id);
    Require(names == expected, "registry lost an acknowledged identity or exposed partial publication");
    std::unique_ptr<axiom::ColumnFamilyHandle> victim;
    const auto status = h.db->GetColumnFamily("victim", &victim);
    Require(present ? status.ok() : status.IsNotFound(), "registry list and lookup disagree");
    if (present) {
        auto iterator = h.db->NewIterator({}, *victim); iterator->SeekToFirst();
        if (program == "drop") {
            Require(iterator->Valid() && iterator->key().ToString() == "anchor" &&
                    iterator->value().ToString() == victim_value, "retained family lost its acknowledged value");
            iterator->Next();
        }
        Require(!iterator->Valid(), "recovered family contains unexpected records"); Ok(iterator->status());
    }
    return present;
}
}

int main(int argc, char** argv) {
    std::filesystem::path root; pid_t child = -1; bool reaped = false, owned_root = false;
    try {
        Require(argc == 6, "usage: test_registry_power_loss ROOT create|drop drop|subset|tear DIRTY_SYNC_BOUNDARY SEED");
        root = argv[1]; const std::string program = argv[2], mode = argv[3];
        Require(program == "create" || program == "drop", "invalid registry program");
        Require(mode == "drop" || mode == "subset" || mode == "tear", "invalid physical loss mode");
        const auto number = [](const char* text) {
            size_t end = 0; const auto n = std::stoull(text, &end);
            Require(text[0] != '-' && end == std::string(text).size(), "invalid unsigned argument"); return n;
        };
        const auto boundary = number(argv[4]), seed = number(argv[5]);
        Require(boundary > 0 && boundary <= 3, "invalid registry sync boundary");
        Require(!std::filesystem::exists(root), "output root must be fresh");
        std::filesystem::create_directories(root);
        owned_root = true;
        Save(root / "trace.json", {{"program", program}, {"mode", mode}, {"boundary", boundary}, {"seed", seed}});
        int pipefd[2]; Require(::pipe(pipefd) == 0, "acknowledgement pipe failed");
        const int receipt = ::open((root / "injection.json").c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
        Require(receipt >= 0, "receipt open failed");
        child = ::fork(); Require(child >= 0, "fork failed");
        if (!child) {
            ::close(pipefd[0]); Child(root, program, mode, unsigned(boundary), seed, pipefd[1], receipt);
        }
        ::close(pipefd[1]); ::close(receipt);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        int status = 0;
        for (;;) {
            const auto got = ::waitpid(child, &status, WNOHANG);
            if (got == child) { reaped = true; break; }
            if (got < 0 && errno == EINTR) continue;
            Require(got == 0 && std::chrono::steady_clock::now() < deadline, "registry child wait failed or timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Require(WIFEXITED(status) && WEXITSTATUS(status) == 86,
                "registry child did not inject physical loss; status=" + std::to_string(status));
        char ack = 0; Require(::read(pipefd[0], &ack, 1) == 1 && ack == 'A', "initial state was not acknowledged");
        ::close(pipefd[0]);
        Json injection; std::ifstream(root / "injection.json") >> injection;
        Require(injection.at("state") == "INJECTED" && injection.at("restored_pages").get<size_t>() > 0,
                "missing physical-loss evidence");
        bool present = false;
        {
            Harness h(root, true, true, 1, {"anchor"}, true); present = Verify(h, program);
            h.families = {}; Ok(h.db->Close()); h.db.reset(); h.mount.reset();
        }
        {
            Harness h(root, true, true, 1, {"anchor"}, true);
            Require(Verify(h, program) == present, "registry recovery changed after clean reopen");
            if (program == "drop" && !present) {
                std::unique_ptr<axiom::ColumnFamilyHandle> replacement;
                Ok(h.db->CreateColumnFamily("victim", {}, &replacement));
                Require(replacement->id() > victim_id, "dropped family identity was reused");
                auto iterator = h.db->NewIterator({}, *replacement); iterator->SeekToFirst();
                Require(!iterator->Valid(), "recreated family resurrected dropped records"); Ok(iterator->status());
            }
            h.families = {}; Ok(h.db->Close()); h.db.reset(); h.mount.reset();
        }
        Save(root / "result.json", {{"state", "PASS"}, {"program", program}, {"injection", injection},
            {"pending_family_present", present},
            {"scope", "Pool-file registry creation/drop-intent and rename publication under physical page loss; no Directory namespace or io_uring flush-write qualification."}});
        std::cout << "PASS pool registry " << program << ' ' << mode << ' ' << boundary << std::endl;
        return 0;
    } catch (const std::exception& error) {
        if (child > 0 && !reaped) { ::kill(child, SIGKILL); int status; while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {} }
        if (owned_root && std::filesystem::exists(root / "trace.json"))
            Save(root / "failure.json", {{"state", "FAILED"}, {"error", error.what()}});
        std::cerr << "FAIL registry loss: " << error.what() << std::endl; return 1;
    }
}
