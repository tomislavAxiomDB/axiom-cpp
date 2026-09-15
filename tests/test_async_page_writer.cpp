#include "async_page_writer.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
namespace io = axiom::storage;
using Writer = axiom::AsyncPageWriter;
constexpr size_t kPage = 4096;
constexpr size_t kBuffer = 16 * kPage;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct File {
    explicit File(const fs::path& path) {
        fd = io::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_DIRECT, 0600);
        Require(fd >= 0, "cannot create direct-I/O output");
    }
    ~File() { if (fd >= 0) (void)io::close(fd); }
    void Seal() {
        Require(io::fsync(fd) == 0, "output fsync failed");
        const int closing = fd;
        fd = -1;
        Require(io::close(closing) == 0, "output close failed");
    }
    int fd = -1;
};

void CheckZero(const uint8_t* data) {
    Require(std::all_of(data, data + kBuffer,
                        [](uint8_t value) { return value == 0; }),
            "reacquired buffer retained bytes from an earlier write");
}

std::array<unsigned char, kBuffer / kPage> Residency(uint8_t* data) {
    std::array<unsigned char, kBuffer / kPage> pages{};
    Require(::mincore(data, kBuffer, pages.data()) == 0, "mincore failed");
    return pages;
}

void CheckDiscarded(uint8_t* data) {
    const auto pages = Residency(data);
    Require(std::all_of(pages.begin(), pages.end(),
                        [](unsigned char value) { return (value & 1u) == 0; }),
            "idle write pages remained resident after discard");
}

void CheckFile(const fs::path& path, const std::vector<uint8_t>& expected) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    Require(bool(stream) && stream.tellg() == static_cast<std::streamoff>(expected.size()),
            "output size changed across writes or rollover");
    std::vector<uint8_t> actual(expected.size());
    stream.seekg(0);
    stream.read(reinterpret_cast<char*>(actual.data()), actual.size());
    Require(bool(stream) && actual == expected, "completed write bytes changed");
}

void CheckPartialAndFullReacquisition(const fs::path& path) {
    File file(path);  // Outlives the writer, including on a failed assertion.
    Writer writer(kBuffer, 1, axiom::IoAccount::kFlushWrite,
                  Writer::RecyclePolicy::kReuseUntilDrain);
    std::vector<uint8_t> expected;
    constexpr std::array<size_t, 5> sizes{{kPage, kBuffer, 2 * kPage, kBuffer, kPage}};
    for (size_t i = 0; i < sizes.size(); ++i) {
        uint8_t* buffer = writer.Acquire();
        Require(reinterpret_cast<uintptr_t>(buffer) % kPage == 0,
                "acquired buffer lost direct-I/O alignment");
        // With one buffer, every call after the first waits for that SAME
        // buffer to be recycled. No Drain can hide a broken reuse-zero path.
        CheckZero(buffer);
        const uint8_t value = static_cast<uint8_t>(i + 1);
        std::memset(buffer, value, sizes[i]);
        expected.insert(expected.end(), sizes[i], value);
        writer.Submit(file.fd, buffer, sizes[i]);
    }
    Require(writer.Drain() == 0, "partial/full writes did not drain");
    file.Seal();
    CheckFile(path, expected);
}

void CheckLazySuffixAndHeldBuffer(const fs::path& path) {
    File file(path);
    Writer writer(kBuffer, 2, axiom::IoAccount::kFlushWrite,
                  Writer::RecyclePolicy::kReuseUntilDrain);
    uint8_t* held = writer.Acquire();
    std::memset(held, 0xA7, kBuffer);
    uint8_t* submitted = writer.Acquire();
    // Do not inspect the virgin suffix: a read would itself fault zero pages
    // and obscure whether recycle eagerly touches the unused mapping.
    std::memset(submitted, 0x51, kPage);
    writer.Submit(file.fd, submitted, kPage);
    uint8_t* returned = writer.Acquire();
    Require(returned == submitted, "two-buffer ownership changed");
    const auto pages = Residency(returned);
    Require((pages[0] & 1u) != 0,
            "reuse discarded the completed prefix before an SST seal");
    Require(std::all_of(pages.begin() + 1, pages.end(),
                        [](unsigned char value) { return (value & 1u) == 0; }),
            "partial recycle faulted the untouched buffer suffix");
    CheckZero(returned);
    std::memset(returned, 0x52, kPage);
    writer.Submit(file.fd, returned, kPage);
    Require(writer.Drain() == 0, "held-buffer drain failed");
    CheckDiscarded(submitted);
    Require(std::all_of(held, held + kBuffer,
                        [](uint8_t value) { return value == 0xA7; }),
            "Drain discarded the producer-held next-SST bytes");

    returned = writer.Acquire();
    CheckZero(returned);
    std::memset(returned, 0xC9, kBuffer);
    writer.Submit(file.fd, held, kBuffer);
    Require(writer.Drain() == 0, "second held-buffer drain failed");
    CheckDiscarded(held);
    Require(std::all_of(returned, returned + kBuffer,
                        [](uint8_t value) { return value == 0xC9; }),
            "Drain discarded the other producer-held buffer");
    writer.Submit(file.fd, returned, kBuffer);
    Require(writer.Drain() == 0, "final held-buffer write failed");
    CheckDiscarded(returned);
    file.Seal();
    std::vector<uint8_t> expected(kPage, 0x51);
    expected.insert(expected.end(), kPage, 0x52);
    expected.insert(expected.end(), kBuffer, 0xA7);
    expected.insert(expected.end(), kBuffer, 0xC9);
    CheckFile(path, expected);
}

void CheckRepeatedRollovers(const fs::path& directory) {
    Writer writer(kBuffer, 2, axiom::IoAccount::kFlushWrite,
                  Writer::RecyclePolicy::kReuseUntilDrain);
    uint8_t* carry = writer.Acquire();
    carry[17] = 0x80;
    for (unsigned ordinal = 0; ordinal < 8; ++ordinal) {
        const fs::path path = directory / ("rollover-" + std::to_string(ordinal));
        File file(path);
        struct DrainBeforeClose {
            Writer& writer;
            ~DrainBeforeClose() { (void)writer.Drain(); }
        } drain_before_close{writer};
        // This page was acquired/prepared before the PREVIOUS fd's Drain.
        std::vector<uint8_t> expected(kPage, 0);
        expected[17] = static_cast<uint8_t>(0x80 + ordinal);
        Require(std::equal(expected.begin(), expected.end(), carry),
                "rollover lost its prepared continuation page");
        writer.Submit(file.fd, carry, kPage);
        uint8_t* full = writer.Acquire();
        CheckZero(full);
        const uint8_t value = static_cast<uint8_t>(ordinal + 1);
        std::memset(full, value, kBuffer);
        expected.insert(expected.end(), kBuffer, value);
        writer.Submit(file.fd, full, kBuffer);
        carry = writer.Acquire();
        CheckZero(carry);
        carry[17] = static_cast<uint8_t>(0x81 + ordinal);
        Require(writer.Drain() == 0, "rollover drain failed");
        Require(carry[17] == static_cast<uint8_t>(0x81 + ordinal),
                "SST seal discarded a producer-owned continuation");
        file.Seal();
        CheckFile(path, expected);
    }
}

void CheckExceptionJoin(const fs::path& path) {
    File file(path);
    try {
        Writer writer(kBuffer, 2, axiom::IoAccount::kFlushWrite,
                      Writer::RecyclePolicy::kReuseUntilDrain);
        for (uint8_t value : {uint8_t{0x63}, uint8_t{0x64}}) {
            uint8_t* buffer = writer.Acquire();
            std::memset(buffer, value, kBuffer);
            writer.Submit(file.fd, buffer, kBuffer);
        }
        throw std::runtime_error("producer stopped");
    } catch (const std::runtime_error& error) {
        Require(std::string(error.what()) == "producer stopped", "unexpected writer failure");
    }
    // Unwinding must have joined every write before its fd can be synced and
    // closed; retained buffers cannot survive the writer's destructor.
    file.Seal();
    std::vector<uint8_t> expected(kBuffer, 0x63);
    expected.insert(expected.end(), kBuffer, 0x64);
    CheckFile(path, expected);
}

void CheckDefaultDiscard(const fs::path& path) {
    File file(path);
    Writer writer(kBuffer, 1);
    uint8_t* buffer = writer.Acquire();
    std::memset(buffer, 0x75, kBuffer);
    writer.Submit(file.fd, buffer, kBuffer);
    uint8_t* returned = writer.Acquire();
    Require(returned == buffer, "default writer lost its buffer");
    CheckDiscarded(returned);
    CheckZero(returned);
    Require(writer.Drain() == 0, "default writer did not drain");
    file.Seal();
    CheckFile(path, std::vector<uint8_t>(kBuffer, 0x75));
}

}  // namespace

int main() {
    char pattern[] = "/tmp/axiom-async-page-writer-XXXXXX";
    const char* created = ::mkdtemp(pattern);
    if (!created) return 1;
    const fs::path directory(created);
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{directory};
    try {
        Require(::sysconf(_SC_PAGESIZE) == static_cast<long>(kPage),
                "writer test requires Axiom's 4096-byte system pages");
        Require(::setenv("AXIOM_IO_SCHED_MODE", "off", 1) == 0 &&
                    ::setenv("AXIOM_INJECT_IO_FAILS", "1", 1) == 0 &&
                    ::setenv("AXIOM_INJECT_IO_SITES", "async-pwrite", 1) == 0,
                "cannot configure deterministic writer retry");
        // The first submitted buffer survives one injected environmental
        // refusal before it may be zeroed/recycled; file bytes verify retry.
        CheckPartialAndFullReacquisition(directory / "partial-full");
        CheckLazySuffixAndHeldBuffer(directory / "held");
        CheckRepeatedRollovers(directory);
        CheckExceptionJoin(directory / "exception");
        CheckDefaultDiscard(directory / "default");
        std::cout << "async page writer reuse, zero tails, drain ownership and retry passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "async page writer: " << error.what() << '\n';
        return 1;
    }
}
