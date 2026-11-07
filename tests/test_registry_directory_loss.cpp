// Bounded Directory registry crash images. This intercepts only the registry's
// file sync and same-directory rename; it is not a general filesystem emulator.
#include "support/model_fixture.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>

extern "C" int __real_fsync(int);
extern "C" int __real_rename(const char*, const char*);

namespace registry_loss {
std::mutex mutex;
bool armed = false, renamed = false;
std::filesystem::path root, directory;
std::string phase;
int receipt = -1;
[[noreturn]] void Fail(const char* message) {
    ::write(STDERR_FILENO, message, std::strlen(message)); ::_exit(87);
}
std::string DescriptorPath(int fd) {
    std::array<char, 4096> bytes{};
    const auto size = ::readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), bytes.data(), bytes.size());
    if (size <= 0 || size_t(size) == bytes.size()) Fail("registry descriptor path failed\n");
    return {bytes.data(), size_t(size)};
}
[[noreturn]] void Crash(int fd, bool temporary) {
    armed = false;
    Json report{{"state", "CRASH_IMAGE"}, {"phase", phase}, {"rename_observed", renamed}};
    if (temporary) {
        struct stat info{};
        if (::fstat(fd, &info) || info.st_size < 2) Fail("registry temporary was not written\n");
        const off_t retained = phase == "temp-lost" ? 0 : info.st_size / 2;
        if (::ftruncate(fd, retained) || __real_fsync(fd)) Fail("registry temporary loss failed\n");
        report["temporary_original_bytes"] = info.st_size;
        report["temporary_retained_bytes"] = retained;
        const int parent = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0 || __real_fsync(parent)) Fail("registry temporary directory sync failed\n");
        ::close(parent);
    } else {
        if (!renamed) Fail("registry rename was not reached\n");
        if (phase == "rename-lost") {
            // The pre-rename namespace contains both the old authoritative
            // registry and the fully synced temporary inode. Hardlinks retain
            // those exact inode contents across the real replacement rename.
            if (__real_rename((root / "before-old").c_str(), (directory / "CFREGISTRY").c_str()) ||
                __real_rename((root / "before-new").c_str(), (directory / "CFREGISTRY.tmp").c_str()))
                Fail("registry namespace restoration failed\n");
        }
        if (__real_fsync(fd)) Fail("registry directory image sync failed\n");
    }
    const auto bytes = report.dump() + '\n';
    if (::write(receipt, bytes.data(), bytes.size()) != ssize_t(bytes.size()) || __real_fsync(receipt))
        Fail("registry image receipt failed\n");
    ::_exit(86);
}
void Arm(const std::filesystem::path& path, const std::string& selected, int receipt_fd) {
    std::lock_guard<std::mutex> lock(mutex);
    if (armed) throw std::runtime_error("registry image already armed");
    root = std::filesystem::canonical(path); directory = root / "db";
    phase = selected; receipt = receipt_fd; armed = true;
}
}

namespace {
void Seed(Harness&, bool, std::unique_ptr<axiom::ColumnFamilyHandle>&);
void Verify(Harness&, bool, bool);
}
int main(int argc, char** argv) {
    std::filesystem::path root; pid_t child = -1; bool reaped = false, owned_root = false;
    try {
        Require(argc == 4, "usage: test_registry_directory_loss ROOT create|drop temp-lost|temp-partial|rename-lost|rename-kept");
        root = argv[1]; const std::string program = argv[2], phase = argv[3];
        Require(program == "create" || program == "drop", "invalid registry program");
        Require(phase == "temp-lost" || phase == "temp-partial" || phase == "rename-lost" || phase == "rename-kept",
                "invalid registry crash phase");
        Require(!std::filesystem::exists(root), "output root must be fresh");
        std::filesystem::create_directories(root);
        owned_root = true;
        Save(root / "trace.json", {{"program", program}, {"phase", phase}, {"backend", "directory"}});
        int pipefd[2]; Require(::pipe(pipefd) == 0, "acknowledgement pipe failed");
        const int receipt = ::open((root / "injection.json").c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
        Require(receipt >= 0, "receipt open failed");
        child = ::fork(); Require(child >= 0, "fork failed");
        if (!child) {
            ::close(pipefd[0]);
            try {
                Harness h(root, true, false, 1, {"anchor"});
                std::unique_ptr<axiom::ColumnFamilyHandle> victim; Seed(h, program == "drop", victim);
                const char ack = 'A'; Require(::write(pipefd[1], &ack, 1) == 1, "initial acknowledgement failed");
                registry_loss::Arm(root, phase, receipt);
                if (program == "create") Ok(h.db->CreateColumnFamily("victim", {}, &victim));
                else Ok(h.db->DropColumnFamily(*victim));
                ::_exit(88);
            } catch (const std::exception& error) {
                std::cerr << "registry image child: " << error.what() << std::endl; ::_exit(89);
            }
        }
        ::close(pipefd[1]); ::close(receipt);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        int status = 0;
        for (;;) {
            const auto got = ::waitpid(child, &status, WNOHANG);
            if (got == child) { reaped = true; break; }
            if (got < 0 && errno == EINTR) continue;
            Require(got == 0 && std::chrono::steady_clock::now() < deadline, "registry image child wait failed or timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Require(WIFEXITED(status) && WEXITSTATUS(status) == 86,
                "registry image was not injected; status=" + std::to_string(status));
        char ack = 0; Require(::read(pipefd[0], &ack, 1) == 1 && ack == 'A', "initial state was not acknowledged");
        ::close(pipefd[0]);
        Json injection; std::ifstream(root / "injection.json") >> injection;
        Require(injection.at("state") == "CRASH_IMAGE" && injection.at("phase") == phase, "wrong registry crash receipt");
        const bool present = (program == "create") == (phase == "rename-kept");
        for (int reopen = 0; reopen < 2; ++reopen) {
            Harness h(root, true, false, 1, {"anchor"}, true); Verify(h, program == "drop", present);
            h.families = {}; Ok(h.db->Close()); h.db.reset();
        }
        Save(root / "result.json", {{"state", "PASS"}, {"program", program}, {"injection", injection},
            {"pending_family_present", present},
            {"scope", "Directory registry temporary truncation and pre/post-rename namespace recovery; no general filesystem or device-loss model."}});
        std::cout << "PASS Directory registry " << program << ' ' << phase << std::endl; return 0;
    } catch (const std::exception& error) {
        if (child > 0 && !reaped) { ::kill(child, SIGKILL); int status; while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {} }
        if (owned_root && std::filesystem::exists(root / "trace.json"))
            Save(root / "failure.json", {{"state", "FAILED"}, {"error", error.what()}});
        std::cerr << "FAIL Directory registry: " << error.what() << std::endl; return 1;
    }
}

extern "C" int __wrap_fsync(int fd) {
    std::lock_guard<std::mutex> lock(registry_loss::mutex);
    if (registry_loss::armed) {
        const std::filesystem::path path = registry_loss::DescriptorPath(fd);
        if (path == registry_loss::directory / "CFREGISTRY.tmp" &&
            (registry_loss::phase == "temp-lost" || registry_loss::phase == "temp-partial"))
            registry_loss::Crash(fd, true);
        if (path == registry_loss::directory && registry_loss::renamed &&
            (registry_loss::phase == "rename-lost" || registry_loss::phase == "rename-kept"))
            registry_loss::Crash(fd, false);
    }
    return __real_fsync(fd);
}
extern "C" int __wrap_rename(const char* from, const char* to) {
    std::lock_guard<std::mutex> lock(registry_loss::mutex);
    const bool target = registry_loss::armed &&
        std::filesystem::path(from) == registry_loss::directory / "CFREGISTRY.tmp" &&
        std::filesystem::path(to) == registry_loss::directory / "CFREGISTRY";
    if (target && registry_loss::phase == "rename-lost") {
        if (::link(to, (registry_loss::root / "before-old").c_str()) ||
            ::link(from, (registry_loss::root / "before-new").c_str()))
            registry_loss::Fail("registry inode preservation failed\n");
    }
    const int result = __real_rename(from, to);
    if (target && result == 0) registry_loss::renamed = true;
    return result;
}

namespace {
void Seed(Harness& h, bool drop, std::unique_ptr<axiom::ColumnFamilyHandle>& victim) {
    axiom::WriteOptions sync; sync.sync = true;
    for (size_t family = 0; family < 3; ++family)
        Ok(h.db->Put(sync, h.Family(family), "anchor", std::string(12000, char('a' + family))));
    if (drop) {
        Ok(h.db->CreateColumnFamily("victim", {}, &victim));
        Require(victim->id() == 3, "unexpected initial victim identity");
        Ok(h.db->Put(sync, *victim, "anchor", std::string(12000, 'v')));
    }
    Ok(h.db->SyncWAL());
}
void Verify(Harness& h, bool drop, bool present) {
    for (size_t family = 0; family < 3; ++family)
        h.model[family]["anchor"] = std::string(12000, char('a' + family));
    h.CheckAll();
    std::vector<axiom::ColumnFamilyDescriptor> descriptors; Ok(h.db->ListColumnFamilies(&descriptors));
    std::map<std::string, uint32_t> names, expected{{"default", 0}, {"alpha", 1}, {"beta", 2}};
    if (present) expected.emplace("victim", 3);
    for (const auto& entry : descriptors)
        Require(names.emplace(entry.name, entry.id).second, "duplicate recovered family");
    Require(names == expected, "registry did not recover the selected namespace image");
    std::unique_ptr<axiom::ColumnFamilyHandle> victim;
    const auto found = h.db->GetColumnFamily("victim", &victim);
    Require(present ? found.ok() : found.IsNotFound(), "registry lookup differs from namespace model");
    if (present) {
        auto cursor = h.db->NewIterator({}, *victim); cursor->SeekToFirst();
        if (drop) {
            Require(cursor->Valid() && cursor->key().ToString() == "anchor" &&
                    cursor->value().ToString() == std::string(12000, 'v'), "acknowledged victim data was lost");
            cursor->Next();
        }
        Require(!cursor->Valid(), "unexpected victim record"); Ok(cursor->status());
    }
}
}
