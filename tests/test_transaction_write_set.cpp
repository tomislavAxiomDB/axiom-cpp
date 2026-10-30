#include "transaction_write_set.h"
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>

namespace {
thread_local size_t allocations = 0;
thread_local size_t fail_allocation = SIZE_MAX;
}
void* operator new(std::size_t size) {
    ++allocations;
    if (fail_allocation != SIZE_MAX && fail_allocation-- == 0) {
        fail_allocation = SIZE_MAX; throw std::bad_alloc();
    }
    if (auto* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
using Set = axiom::TransactionWriteSet;
using Type = axiom::RecordType;
using Model = std::map<std::string, std::pair<Type, std::string>>;
void Require(bool test, const char* message) { if (!test) throw std::runtime_error(message); }
void Check(const Set& set, const Model& model) {
    Require(set.Size() == model.size(), "write set cardinality");
    const auto& order = set.Ordered(); auto expected = model.begin();
    for (auto id : order) {
        const auto row = set.At(id); const auto found = set.Find(expected->first);
        Require(found && row.first == expected->first && row.second.type == expected->second.first &&
                row.second.bytes == expected->second.second && found->type == row.second.type &&
                found->bytes == row.second.bytes, "exact lookup/ordered view differs from model");
        ++expected;
    }
    Require(set.StoredBytes() <= 2 * set.LiveBytes() && set.ByteCapacity() <= 4 * set.LiveBytes(),
            "obsolete values escaped bounded storage");
}
void ModelAndSnapshots() {
    Set set; Model model; std::mt19937_64 random(20261030);
    for (size_t i = 0; i < 12000; ++i) {
        std::string key(random() % 17, '\0');
        for (auto& byte : key) byte = static_cast<char>(random() % 7);
        std::string value(random() % 257, '\0');
        for (auto& byte : value) byte = static_cast<char>(random());
        const auto type = static_cast<Type>(random() % 4);
        set.Set(key, type, value); model[key] = {type, value};
        if (i % 113 == 0) {
            auto saved = set; const auto saved_model = model;
            set.Set(key, Type::kPut, std::string(4096, 'x'));
            Check(saved, saved_model); set = std::move(saved); Check(set, model);
        }
    }
    Check(set, model);
    // Repeated overwrites of one key must not retain an append-only history.
    set.Clear(); model.clear();
    for (size_t i = 0; i < 10000; ++i) {
        std::string value(i % 2 ? 7 : 8192, static_cast<char>(i));
        set.Set("one", Type::kPut, value); model["one"] = {Type::kPut, value}; Check(set, model);
    }
    const auto borrowed = set.Find("one")->bytes;
    set.Set("another-key", Type::kPut, borrowed); model["another-key"] = model["one"]; Check(set, model);
    set.Clear(); Check(set, {});
}
void FailureAtomicity() {
    for (bool replace : {false, true}) for (size_t fail = 0;; ++fail) {
        Set set; Model model;
        for (const auto* key : {"a", "b", "c", "d"}) {
            set.Set(key, Type::kPut, std::string(1024, *key)); model[key] = {Type::kPut, std::string(1024, *key)};
        }
        const std::string key = replace ? "a" : "new-long-key-in-another-buffer";
        const std::string value = replace ? std::string(32768, 'x') : std::string(2048, 'y');
        bool success = false;
        fail_allocation = fail;
        try { set.Set(key, Type::kMerge, value); success = true; } catch (const std::bad_alloc&) {}
        fail_allocation = SIZE_MAX;
        if (success) model[key] = {Type::kMerge, value};
        Check(set, model);
        if (success) break;
        Require(fail < 100, "allocation fault loop failed to reach completion");
    }
}
void AllocationShape() {
    Set set; std::vector<std::string> keys;
    for (size_t i = 0; i < 4096; ++i) keys.push_back("long-native-transaction-key-" + std::to_string(i));
    const std::string value(128, 'v'); const auto before = allocations;
    for (const auto& key : keys) set.Set(key, Type::kPut, value);
    const auto used = allocations - before;
    Require(used < keys.size() / 16, "staging still allocates per key");
    std::cout << "4096 writes: " << used << " buffer growth allocations\n";
}
}
int main() {
    try { ModelAndSnapshots(); FailureAtomicity(); AllocationShape(); std::cout << "PASS compact transaction write storage\n"; }
    catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
