#include "rinne_rt.h"
#include "handle_table.h"

#include <cstdint>
#include <iostream>

int main() {
    if (rinne_handle_entry_size() != sizeof(HandleEntry)) {
        std::cerr << "public Rinne handle-entry size drifted from its layout\n";
        return 1;
    }

    rinne_memory_stats initial{};
    rinne_get_memory_stats(&initial);
    if (initial.struct_version != 1 ||
        initial.handle_table_reserved_bytes == 0 ||
        initial.megaslab_reserved_bytes == 0 ||
        initial.meta_reserved_bytes == 0) {
        std::cerr << "initial Rinne ledger is incomplete\n";
        return 1;
    }

    const uint64_t small = rinne_halloc(100);
    const uint64_t large = rinne_halloc(256u << 10);
    if (small == 0 || large == 0) {
        std::cerr << "Rinne test allocation failed\n";
        return 1;
    }
    auto* small_bytes = static_cast<std::uint8_t*>(
        rinne_pin_and_translate_v14(small));
    auto* large_bytes = static_cast<std::uint8_t*>(
        rinne_pin_and_translate_v14(large));
    small_bytes[0] = 7;
    large_bytes[0] = 9;
    large_bytes[(256u << 10) - 1] = 11;
    rinne_release_v14(large);
    rinne_release_v14(small);

    rinne_memory_stats live{};
    rinne_get_memory_stats(&live);
    if (live.handle_live < initial.handle_live + 2 ||
        live.handle_peak_live < live.handle_live ||
        live.active_slab_count == 0 || live.active_slab_bytes == 0 ||
        live.large_live_regions == 0 ||
        live.large_live_reserved_bytes < (256u << 10) ||
        live.handle_table_highwater_bytes == 0) {
        std::cerr << "live Rinne ledger did not account for allocations\n";
        return 1;
    }

    rinne_hfree(large);
    rinne_hfree(small);
    rinne_trim();
    rinne_memory_stats freed{};
    rinne_get_memory_stats(&freed);
    if (freed.handle_live != initial.handle_live ||
        freed.handle_retirements < initial.handle_retirements + 2 ||
        freed.large_live_regions != initial.large_live_regions ||
        freed.large_cached_regions <= initial.large_cached_regions) {
        std::cerr << "freed Rinne ledger did not reconcile\n";
        return 1;
    }

    const uint64_t reused = rinne_halloc(100);
    rinne_memory_stats recycled{};
    rinne_get_memory_stats(&recycled);
    rinne_hfree(reused);
    if (reused == 0 ||
        recycled.handle_recycled_allocations <=
            freed.handle_recycled_allocations) {
        std::cerr << "handle recycling was not counted\n";
        return 1;
    }

    std::cout << "Rinne memory ledger test passed\n";
    return 0;
}
