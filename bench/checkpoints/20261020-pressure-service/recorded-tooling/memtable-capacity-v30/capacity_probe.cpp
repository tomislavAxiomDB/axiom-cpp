#include "memtable.h"
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    const size_t logical = std::stoull(argv[1]);
    const size_t limit = std::stoull(argv[2]);
    const size_t expected = std::stoull(argv[3]);
    const size_t expected_charge = std::stoull(argv[4]);
    axiom::Memtable table(logical, 128, limit);
    std::array<uint8_t, 134> value{};
    size_t count = 0;
    for (;;) {
        uint64_t key = count;
        const auto status = table.Put(reinterpret_cast<const uint8_t*>(&key),
                                      sizeof(key), value.data(), value.size(), count + 1);
        if (status == axiom::Memtable::PutResult::kFull) break;
        if (status != axiom::Memtable::PutResult::kInserted)
            throw std::runtime_error("unexpected admission status");
        ++count;
        if (table.IsFull()) break;
        if (count > expected) throw std::runtime_error("capacity exceeds prediction");
    }
    const auto memory = table.GetMemoryUsage();
    std::cout << "records=" << count << " expected=" << expected
              << " resident_limit=" << limit << " predicted_charge=" << expected_charge
              << " actual_charge=" << memory.BudgetedBytes() << '\n';
    if (count != expected) throw std::runtime_error("capacity differs from prediction");
    if (!table.IsFull()) throw std::runtime_error("full state not published");
    if (memory.BudgetedBytes() != expected_charge || memory.BudgetedBytes() > limit)
        throw std::runtime_error("native memory charge differs from prediction or exceeds limit");
}
