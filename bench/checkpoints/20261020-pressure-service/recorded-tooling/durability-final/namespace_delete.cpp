// Benchmark lifecycle helper: delete one explicitly enumerated child only.
// The caller holds the benchmark lock and verifies the physical device/catalog.
#include "storage_io.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace io = axiom::storage;
using Json = nlohmann::json;
struct Entry {
    std::string name;
    bool directory;
    uint64_t bytes;
};

void List(const std::string& root, const std::string& path, std::vector<Entry>& entries) {
    if (io::fs::is_directory(path)) {
        for (const auto& child : io::fs::directory_iterator(path))
            List(root, child.path().string(), entries);
        entries.push_back({path.substr(root.size() + 1), true, 0});
    } else {
        if (!io::fs::is_regular_file(path)) throw std::runtime_error("unexpected file type");
        entries.push_back({path.substr(root.size() + 1), false, io::fs::file_size(path)});
    }
}

int main(int argc, char** argv) {
    try {
        if (argc != 6) throw std::runtime_error("usage: namespace-delete raw|file BACKING LOGICAL_ROOT CHILD EXPECTED_JSON");
        const std::string backend = argv[1], backing = argv[2], root = argv[3], child = argv[4];
        if ((backend != "raw" && backend != "file") || root.empty() || root.front() != '/' ||
            root.back() == '/' || child.empty() || child == "." || child == ".." ||
            child.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != std::string::npos)
            throw std::runtime_error("invalid pool or child namespace");
        Json expected;
        std::ifstream input(argv[5]); input >> expected;
        if (expected.at("confirm_namespace") != child || expected.at("backing") != backing ||
            expected.at("logical_root") != root)
            throw std::runtime_error("deletion manifest identity differs");
        io::Mount mount(root, {backend == "raw" ? io::Backend::RawDevice : io::Backend::PrewrittenFile, backing});
        if (mount.stats().capacity_bytes != expected.at("capacity_bytes").get<uint64_t>())
            throw std::runtime_error("pool capacity differs");
        const std::string path = root + "/" + child;
        if (!io::fs::is_directory(path)) throw std::runtime_error("child namespace missing");
        std::vector<Entry> entries;
        List(root, path, entries);
        Json observed = Json::array();
        for (const auto& entry : entries)
            observed.push_back({{"name", entry.name}, {"directory", entry.directory}, {"bytes", entry.bytes}});
        auto wanted = expected.at("entries");
        auto order = [](const Json& a, const Json& b) { return a.at("name").get<std::string>() < b.at("name").get<std::string>(); };
        std::sort(observed.begin(), observed.end(), order);
        std::sort(wanted.begin(), wanted.end(), order);
        if (observed != wanted) throw std::runtime_error("child contents changed; refusing deletion");
        for (const auto& entry : entries) {
            if (entry.name != child && entry.name.rfind(child + "/", 0) != 0)
                throw std::runtime_error("entry escaped child namespace");
        }
        // List is in postorder. Validate every name before the first removal.
        for (const auto& entry : entries)
            if (!io::fs::remove(root + "/" + entry.name)) throw std::runtime_error("remove failed");
        mount.sync();
        std::cout << Json({{"status", "PASS"}, {"namespace", child}, {"removed_entries", entries.size()}}).dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
