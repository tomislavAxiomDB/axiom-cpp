#include "database.h"

#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
struct DatabaseSnapshotTestPeer {
    static std::shared_ptr<MemtableRecyclers> Recyclers(Database& db) {
        return db.memtable_recyclers_;
    }
};
}

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
axiom::DatabaseConfig Fixture(const std::string& path, bool bounded) {
    // Small native correctness fixture, separate from representative profiles.
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.disable_wal = true;
    c.size_tiered = true; c.rolling_bottom = false;
    c.num_memtables = 4; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.max_adaptive_memtable_size = c.max_memtable_size;
    c.num_flush_threads = 4; c.num_flush_sort_threads = 4;
    c.num_compaction_threads = 4; c.merge_partitions = 2;
    c.k_l0 = 8; c.k_general = 8; c.l0_max_generations = 4;
    c.memtable_pipeline_budget_bytes = bounded ? 32u << 20 : 0;
    c.resident_pipeline_budget_bytes = bounded ? 96u << 20 : 0;
    c.fused_l0_promotion = false; c.coalesced_l0_flush = false;
    c.trlmap_bit_space_power = 24; c.trlmap_lookahead_bits = 8;
    c.trlmap_governor_fpr = 0.0;
    c.malloc_trim_interval_ms = 0;
    return c;
}
void Exercise(const std::string& root, bool close_first) {
    auto a = std::make_unique<axiom::Database>(Fixture(root + "/a", false));
    auto pools_a = axiom::DatabaseSnapshotTestPeer::Recyclers(*a);
    std::weak_ptr<axiom::MemtableRecyclers> lifetime_a = pools_a;
    constexpr size_t slab_bytes = 1u << 20;
    auto slab = std::make_unique<uint8_t[]>(slab_bytes);
    Require(pools_a->slabs.Put(slab.get(), slab_bytes), "configured legacy cap rejected its slab");
    slab.release();
    pools_a.reset();
    Require(a->GetMemtableMemoryStats().recycled_slab_bytes == slab_bytes,
            "owner A did not report its retained slab");
    auto b = std::make_unique<axiom::Database>(Fixture(root + "/b", true));
    Require(a->GetMemtableMemoryStats().recycled_slab_bytes == slab_bytes &&
            b->GetMemtableMemoryStats().recycled_slab_bytes == 0,
            "opening a hard-budget database cleared or inherited another owner's pool");
    auto pools_b = axiom::DatabaseSnapshotTestPeer::Recyclers(*b);
    std::weak_ptr<axiom::MemtableRecyclers> lifetime_b = pools_b;
    slab = std::make_unique<uint8_t[]>(slab_bytes);
    Require(!pools_b->slabs.Put(slab.get(), slab_bytes), "hard-budget owner retained an unfunded slab");
    pools_b.reset();
    if (close_first) a.reset();
    else b.reset();
    Require((close_first ? lifetime_a : lifetime_b).expired(),
            "destroyed database retained a recycler ownership cycle");
    auto& survivor = close_first ? b : a;
    if (!close_first)
        Require(survivor->GetMemtableMemoryStats().recycled_slab_bytes == slab_bytes,
                "closing B cleared A's retained slab");
    const uint8_t key[] = {1, 2, 3}, value[] = {4, 5, 6};
    Require(!survivor->Put(key, sizeof key, value, sizeof value), "surviving owner cannot write");
    survivor->ForceFlush();
    std::vector<uint8_t> actual;
    std::error_code error;
    Require(survivor->Get(key, sizeof key, actual, error) && !error &&
            actual == std::vector<uint8_t>(value, value + sizeof value),
            "surviving owner lost its data after the other owner closed");
    survivor.reset();
    Require(lifetime_a.expired() && lifetime_b.expired(), "closed owners retained recycler state");
}
}

int main() {
    char pattern[] = "/tmp/axiom-owner-isolation-XXXXXX";
    const char* made = ::mkdtemp(pattern);
    if (!made) return 1;
    const std::string root(made);
    try {
        Exercise(root + "/first", true);
        Exercise(root + "/second", false);
        std::filesystem::remove_all(root);
        std::cout << "PASS database recycler ownership, caps, accounting and either close order\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
