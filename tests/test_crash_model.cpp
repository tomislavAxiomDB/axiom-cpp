// Process-crash model: acknowledged SYNC operations survive; recovered state
// must be one complete write-program prefix, including at most the submitted
// operation whose response was lost. This does not emulate host power loss.
#include "support/model_fixture.h"
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <poll.h>
#include <sys/wait.h>

namespace {
struct Event { uint64_t kind, operation; };
enum : uint64_t { kBegin = 1, kAck = 2, kError = 3, kDone = 4 };
void Send(int fd, Event event) {
    const auto* data = reinterpret_cast<const char*>(&event); size_t at = 0;
    while (at < sizeof(event)) {
        const auto count = ::write(fd, data + at, sizeof(event) - at);
        if (count < 0 && errno == EINTR) continue;
        Require(count > 0, "acknowledgement pipe write failed"); at += static_cast<size_t>(count);
    }
}
bool Receive(int fd, Event* event, std::chrono::steady_clock::time_point deadline) {
    size_t at = 0; auto* data = reinterpret_cast<char*>(event);
    while (at < sizeof(*event)) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        Require(left > 0, "writer acknowledgement deadline exceeded");
        pollfd descriptor{fd, POLLIN, 0};
        const int ready = ::poll(&descriptor, 1, static_cast<int>(std::min<int64_t>(left, INT_MAX)));
        if (ready < 0 && errno == EINTR) continue;
        Require(ready > 0, "writer acknowledgement poll failed or timed out");
        const auto count = ::read(fd, data + at, sizeof(*event) - at);
        if (count < 0 && errno == EINTR) continue;
        if (!count) { Require(at == 0, "partial acknowledgement frame"); return false; }
        Require(count > 0, "writer acknowledgement read failed"); at += static_cast<size_t>(count);
    }
    return true;
}
void Reference(Model& model, const Json& op) {
    const auto kind = op.at("op").get<std::string>();
    if (kind == "mutate") { const auto& change = op.at("change"); Apply(model[change.at("family")], change); return; }
    if (kind == "transaction" && op.at("abort").get<bool>()) return;
    auto next = model; std::vector<Model> saves;
    for (const auto& change : op.at("changes")) {
        if (change.at("kind") == "save") saves.push_back(next);
        else if (change.at("kind") == "rollback-save") {
            Require(!saves.empty(), "reference savepoint missing"); next = std::move(saves.back()); saves.pop_back();
        } else Apply(next[change.at("family")], change);
    }
    model.swap(next);
}
Model ReadRecovered(Harness& harness) {
    Model result;
    for (size_t family = 0; family < 3; ++family) {
        Require(harness.Family(family).id() == family, "crash changed initialized family identity");
        auto cursor = harness.db->NewIterator({}, harness.Family(family)); cursor->SeekToFirst();
        while (cursor->Valid()) {
            Require(result[family].emplace(cursor->key().ToString(), cursor->value().ToString()).second, "duplicate recovered key");
            cursor->Next();
        }
        Ok(cursor->status());
    }
    return result;
}
bool Same(const Model& a, const Model& b) {
    for (uint32_t family = 0; family < 3; ++family) if (View(a, family) != View(b, family)) return false;
    return true;
}
void Child(const std::filesystem::path& root, const Json& trace, int output) {
    try {
        std::vector<std::string> keys; for (const auto& key : trace.at("keys")) keys.push_back(Unhex(key));
        Harness harness(root, true, trace.at("pool"), 1, std::move(keys));
        size_t operation = 0;
        for (const auto& op : trace.at("operations")) {
            Send(output, {kBegin, operation}); harness.Run(op); Send(output, {kAck, operation}); ++operation;
        }
        Send(output, {kDone, operation}); ::_exit(0);
    } catch (const std::exception& error) {
        Save(root / "child-error.json", {{"error", error.what()}});
        Send(output, {kError, 0}); ::_exit(2);
    }
}
} // namespace

int main(int argc, char** argv) {
    pid_t child = -1; int input = -1; bool reaped = false;
    std::filesystem::path root; Json result;
    try {
        Require(argc == 9, "usage: test_crash_model ROOT SEED GENERATED_OPS KEYS VALUE_BYTES directory|pool KILL_AFTER_ACKS TIMEOUT_MS");
        const auto number = [](const char* value) {
            size_t end = 0; const auto result = std::stoull(value, &end);
            Require(value[0] != '-' && end == std::string(value).size(), "invalid unsigned argument"); return result;
        };
        root = argv[1]; const auto backend = std::string(argv[6]);
        Require(backend == "directory" || backend == "pool", "invalid backend");
        auto trace = Generate(number(argv[2]), number(argv[3]), number(argv[4]), 1, number(argv[5]), true, backend == "pool");
        Json writes = Json::array();
        for (auto op : trace["operations"]) {
            const auto kind = op.at("op").get<std::string>();
            if (kind != "mutate" && kind != "batch" && kind != "transaction") continue;
            if (kind == "transaction") op["abort"] = false;
            if (writes.empty()) op["sync"] = true;
            writes.push_back(std::move(op));
        }
        trace["operations"] = std::move(writes);
        const auto kill_after = number(argv[7]), timeout_ms = number(argv[8]);
        Require(kill_after > 0 && kill_after < trace["operations"].size() && timeout_ms > 0 && timeout_ms <= INT_MAX, "invalid crash schedule");
        Require(!std::filesystem::exists(root), "output root must be fresh");
        std::filesystem::create_directories(root); Save(root / "trace.json", trace);
        int pipefd[2]; Require(::pipe(pipefd) == 0, "pipe failed");
        child = ::fork(); Require(child >= 0, "fork failed");
        if (!child) { ::close(pipefd[0]); Child(root, trace, pipefd[1]); ::_exit(3); }
        ::close(pipefd[1]); input = pipefd[0];
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        size_t acknowledged = 0, submitted = 0, last_sync = 0;
        Json events = Json::array(); bool killed = false;
        Event event{};
        while (Receive(input, &event, deadline)) {
            events.push_back({{"kind", event.kind}, {"operation", event.operation}});
            Require(event.operation < trace["operations"].size(), "writer exceeded its trace");
            if (event.kind == kBegin) {
                Require(event.operation == acknowledged && submitted == acknowledged, "submission order mismatch");
                ++submitted;
            } else if (event.kind == kAck) {
                Require(event.operation == acknowledged && submitted == acknowledged + 1, "acknowledgement order mismatch");
                ++acknowledged;
                if (trace["operations"][event.operation].at("sync").get<bool>()) last_sync = acknowledged;
                if (!killed && acknowledged >= kill_after) {
                    Require(::kill(child, SIGKILL) == 0, "writer could not be killed"); killed = true;
                }
            } else throw std::runtime_error("writer ended or failed before the requested crash");
        }
        ::close(input); input = -1;
        int status = 0; Require(::waitpid(child, &status, 0) == child, "waitpid failed"); reaped = true;
        Require(killed && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "writer was not killed by SIGKILL");
        Require(!std::filesystem::exists(root / "child-error.json"), "writer reported an operation failure");
        Require(last_sync > 0 && last_sync <= acknowledged && submitted <= acknowledged + 1, "invalid durability interval");
        Save(root / "acknowledgements.json", {{"events", events}, {"acknowledged", acknowledged},
            {"last_acknowledged_sync", last_sync}, {"submitted", submitted}, {"signal", SIGKILL}});
        std::vector<std::string> keys; for (const auto& key : trace.at("keys")) keys.push_back(Unhex(key));
        Harness recovered(root, true, backend == "pool", 1, std::move(keys), true);
        const auto actual = ReadRecovered(recovered);
        Model prefix; bool matched = false; size_t matched_prefix = 0;
        for (size_t i = 0; i < submitted; ++i) {
            Reference(prefix, trace["operations"][i]);
            if (i + 1 >= last_sync && Same(prefix, actual)) {
                matched = true; matched_prefix = i + 1; recovered.model = prefix; break;
            }
        }
        Require(matched, "recovery was not a legal atomic prefix after the last acknowledged synchronous write");
        recovered.CheckAll(); recovered.families = {}; Ok(recovered.db->Close()); recovered.db.reset(); recovered.mount.reset();
        result = {{"state", "PASS"}, {"seed", trace["seed"]}, {"backend", backend}, {"acknowledged", acknowledged},
            {"last_acknowledged_sync", last_sync}, {"submitted", submitted}, {"matched_prefix", matched_prefix},
            {"scope", "Process SIGKILL and WAL recovery, not host power-loss emulation."}};
        Save(root / "result.json", result); std::cout << "CRASH MODEL PASS " << result.dump() << std::endl; return 0;
    } catch (const std::exception& error) {
        if (child > 0 && !reaped) { ::kill(child, SIGKILL); int status = 0; while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {} }
        if (input >= 0) ::close(input);
        result = {{"state", "FAILED"}, {"error", error.what()}};
        if (!root.empty() && std::filesystem::exists(root / "trace.json")) Save(root / "failure.json", result);
        std::cerr << "CRASH MODEL FAILED " << result.dump() << std::endl; return 1;
    }
}
