#include "storage_io.h"
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace io = axiom::storage;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
int main(int argc, char** argv) {
    try {
        Require(argc == 4, "usage: namespace-check create|full|retained BACKING ROOT");
        const std::string mode = argv[1], backing = argv[2], root = argv[3];
        Require(mode == "create" || mode == "full" || mode == "retained", "invalid mode");
        if (mode == "create") io::CreatePrewrittenFile(backing, 128ull << 20);
        io::Mount mount(root, {io::Backend::PrewrittenFile, backing});
        const std::vector<std::string> names = {
            "retained-root.bin", "retained-sibling/data.bin",
            "child-to-delete/a.bin", "child-to-delete/nested/b.bin"};
        if (mode == "create") {
            io::fs::create_directories(root + "/retained-sibling");
            io::fs::create_directories(root + "/child-to-delete/nested");
        }
        for (size_t i = 0; i < names.size(); ++i) {
            if (mode == "retained" && i >= 2) continue;
            const std::string path = root + "/" + names[i];
            const std::vector<uint8_t> expected(4096 * (i + 1), static_cast<uint8_t>(17 + i));
            const int fd = io::open(path.c_str(), mode == "create" ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY);
            Require(fd >= 0, "open logical file");
            if (mode == "create")
                Require(io::pwrite(fd, expected.data(), expected.size(), 0) == static_cast<ssize_t>(expected.size()),
                        "populate logical file");
            std::vector<uint8_t> observed(expected.size());
            Require(io::pread(fd, observed.data(), observed.size(), 0) == static_cast<ssize_t>(observed.size()) &&
                    observed == expected, "logical file bytes changed");
            Require(io::close(fd) == 0, "close logical file");
        }
        if (mode == "retained") Require(!io::fs::exists(root + "/child-to-delete"), "child survived deletion");
        mount.sync();
        std::cout << "PASS " << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
