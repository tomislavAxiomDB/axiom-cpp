#include "shared_page_cache.h"
#include "pipeline_cache_policy.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
std::atomic<bool> fail_discard{false};
}
extern "C" int __real_madvise(void*, size_t, int);
extern "C" int __wrap_madvise(void* address, size_t bytes, int advice) {
    if (advice == MADV_DONTNEED && fail_discard.exchange(false)) {
        // Worst case: payload was discarded, but keys are still present when
        // the syscall reports failure. No old valid bit may survive recovery.
        const auto metadata = axiom::ElasticPageCache::kMetadataBytes;
        __real_madvise(static_cast<uint8_t*>(address) + metadata,
                       bytes - metadata, advice);
        errno = EIO;
        return -1;
    }
    return __real_madvise(address, bytes, advice);
}

namespace {
using Budget = axiom::MemtableBudgetController;
using Elastic = axiom::ElasticPageCache;
using Key = axiom::PageCache::Key;
using Page = std::array<uint64_t, 512>;
constexpr size_t U = Elastic::kSlabBytes;
void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
Key KeyInShard(size_t shard, uint64_t incarnation = 1, uint64_t offset = 0) {
    for (uint64_t i = offset;; ++i) {
        Key k{incarnation, 7, i};
        if (axiom::PageCache::KeyHash{}(k) % 64 == shard) return k;
    }
}
Page Contents(const Key& k) {
    Page p;
    for (size_t i = 0; i < p.size(); ++i)
        p[i] = k.incarnation * 0x9e3779b97f4a7c15ULL + k.page * 1234567 + i;
    return p;
}
}

namespace axiom {
struct SharedPageCacheTestPeer {
    static void HoldCopy(ElasticPageCache& c, size_t shard,
                         std::promise<void>& entered, std::future<void>& release) {
        std::lock_guard<std::mutex> lock(c.shards_[shard].mutex);
        entered.set_value();
        release.wait();
    }
    static bool PhysicalPagesReleased(ElasticPageCache& c, size_t shard) {
        std::array<unsigned char, ElasticPageCache::kSlabBytes / 4096> pages{};
        Check(::mincore(c.shards_[shard].base, ElasticPageCache::kSlabBytes,
                        pages.data()) == 0, "mincore failed");
        for (auto page : pages) if (page & 1) return false;
        return true;
    }
};
}

namespace {
void AccountingAndFloor() {
    Budget budget(8 * U, U, 4096, 10 * U);
    auto active = budget.Reserve(2 * U);
    axiom::SharedPageCache cache(65536);
    cache.EnableBorrowing(budget);
    cache.SetElasticTarget(8 * U, U);
    Check(budget.GetSnapshot().cache_reserved_bytes == 5 * U, "headroom not retained");
    const auto key = KeyInShard(0);
    auto page = Contents(key); Page result{};
    cache.Insert(key, page.data());
    Check(cache.Lookup(key, result.data()) && page == result, "cache bytes wrong");
    auto successor = budget.Reserve(5 * U);
    const auto s = budget.GetSnapshot();
    Check(successor.bytes() == 5 * U && s.reserved_bytes == 7 * U &&
          s.cache_reserved_bytes == U && s.cache_reclaims == 1,
          "cache changed the no-cache grant or exceeded the cap");
    auto last = budget.Reserve(U);
    Check(budget.GetSnapshot().cache_reserved_bytes == 0, "final loan not reclaimed");
    Check(cache.GetStats().floor_bytes == 65536 && cache.GetStats().slots == 16,
          "obligatory capacity was reclaimed");
    Check(cache.Lookup(key, result.data()) && result == page, "floor contents lost on reclaim");
    cache.DropIncarnation(key.incarnation);
    Check(!cache.Lookup(key, result.data()), "retired incarnation remained cached");
    auto fold = budget.ReserveWorkspace(2 * U);
    Check(fold.bytes() == 2 * U, "cache stole fold workspace");
}

void OptionalZeroFloor() {
    Budget budget(4 * U, U, 4096);
    axiom::SharedPageCache cache(0);
    Check(!cache.enabled(), "empty fixed cache was enabled");
    cache.EnableBorrowing(budget);
    cache.SetElasticTarget(U, U);
    const auto key = KeyInShard(0); const auto data = Contents(key); Page output{};
    cache.Insert(key, data.data());
    Check(cache.Lookup(key, output.data()) && output == data, "zero-floor cache cannot serve hits");
    cache.SetElasticTarget(0, 0);
    Check(!cache.Lookup(key, output.data()) && cache.GetStats().slots == 0 &&
          cache.GetStats().floor_bytes == 0, "zero-floor cache did not fully yield");
}

void CopyLifetimeAndIndependentProgress() {
    Budget budget(8 * U, U, 4096, 10 * U);
    auto active = budget.Reserve(2 * U);
    auto cache = Elastic::Create(budget);
    cache->SetTarget(6 * U, 0);
    const auto key = KeyInShard(5); const auto page = Contents(key);
    cache->Insert(key, page.data());
    std::promise<void> entered, release;
    auto release_future = release.get_future();
    auto held = std::async(std::launch::async, [&] {
        axiom::SharedPageCacheTestPeer::HoldCopy(*cache, 5, entered, release_future);
    });
    entered.get_future().wait();
    auto writer = std::async(std::launch::async, [&] { return budget.Reserve(2 * U); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!budget.GetSnapshot().pending_memtables &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    const auto before = budget.GetSnapshot();
    auto independent = std::async(std::launch::async, [&] {
        auto fold = budget.ReserveWorkspace(2 * U);
        const auto other = KeyInShard(0); const auto data = Contents(other);
        Page output{};
        cache->Insert(other, data.data());
        return fold.bytes() == 2 * U && cache->Lookup(other, output.data()) && output == data;
    });
    const bool progressed = independent.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool blocked = writer.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
    // Release before assertions so a failed check cannot strand async teardown.
    release.set_value(); held.get();
    auto next = writer.get();
    Check(progressed && independent.get(), "unrelated reads or folds waited for held copy");
    Check(blocked && before.reserved_bytes == 2 * U && before.cache_reserved_bytes == 6 * U,
          "loan returned before the protected copy completed");
    Check(next.bytes() == 2 * U, "writer did not reclaim its original grant");
    Check(axiom::SharedPageCacheTestPeer::PhysicalPagesReleased(*cache, 5),
          "cache charge was returned without dropping physical pages");
    cache.reset();
    Check(budget.GetSnapshot().cache_reserved_bytes == 0, "teardown leaked loan");
}

void CopiesDuringResize() {
    Budget budget(160 * U, U, 4096);
    auto cache = Elastic::Create(budget);
    cache->SetTarget(128 * U, U);
    std::atomic<bool> bad{false};
    std::atomic<uint64_t> hits{0};
    std::vector<std::thread> workers;
    for (size_t t = 0; t < 6; ++t) workers.emplace_back([&, t] {
        for (size_t i = 0; i < 12000; ++i) {
            Key key{1 + i % 4, 7, (i * 19 + t * 3) % 2048};
            const auto data = Contents(key); Page output{};
            cache->Insert(key, data.data());
            if (cache->Lookup(key, output.data())) {
                if (output != data) bad.store(true);
                ++hits;
            }
        }
    });
    for (size_t i = 0; i < 80; ++i) {
        cache->SetTarget((i % 3 ? 128 : 32) * U, U);
        cache->DropIncarnation(1 + i % 4);
        const auto s = budget.GetSnapshot();
        Check(s.reserved_bytes + s.cache_reserved_bytes <= s.memtable_limit_bytes,
              "concurrent resize exceeded shared bound");
    }
    for (auto& thread : workers) thread.join();
    Check(!bad.load() && hits.load(), "torn/wrong-incarnation page during resize");
    cache->SetTarget(0, 0);
    Check(cache->GetStats().resident == 0 && budget.GetSnapshot().cache_reserved_bytes == 0,
          "cache did not drain completely");
}

void Policy() {
    axiom::PipelineCachePolicy p;
    axiom::PipelineCachePolicy::Sample s;
    s.pipeline_bytes = 608u << 20; s.reserved_bytes = 480u << 20;
    s.minimum_set_bytes = 120u << 20; s.now_ns = 1;
    auto step = [&](uint64_t fill, uint64_t drain, uint64_t reads) {
        s.now_ns += axiom::PipelineCachePolicy::kTickNs;
        s.admitted_bytes += fill; s.retired_bytes += drain; s.read_requests += reads;
        s.cache_misses += reads;
        return p.Observe(s);
    };
    step(0, 0, 0);
    Check(step(0, 0, 100).target_bytes == 0, "grew on one demand sample");
    step(0, 0, 100); step(0, 0, 100);
    auto quiet = step(0, 0, 100);
    Check(quiet.target_bytes > 0, "read demand could not borrow idle capacity");
    s.cache_bytes = 64u << 20;
    const auto balanced = step(64u << 20, 64u << 20, 100);
    Check(balanced.target_bytes >= s.cache_bytes &&
          balanced.fill_bytes_per_sec == balanced.drain_bytes_per_sec,
          "write count alone evicted cache while flush kept up");
    const auto pressure = step(64u << 20, 0, 100);
    Check(pressure.target_bytes >= s.cache_bytes && pressure.write_headroom_bytes == 0,
          "already-reserved growth was charged twice / shed useful cache");
    s.cache_bytes = 0;
    Check(step(0, 0, 100).target_bytes == 0, "regrew immediately after pressure reclaim");
    s.pending_memtables = 1;
    s.cache_bytes = 32u << 20;
    Check(step(0, 0, 100).target_bytes == s.cache_bytes,
          "pending writer caused speculative growth or wholesale eviction");
    s.pending_memtables = 0;
    axiom::PipelineCachePolicy::Decision idle;
    for (int i = 0; i < 16; ++i) idle = step(0, 0, 0);
    Check(idle.target_bytes == s.cache_bytes && idle.idle_writes,
          "quiet reads shed cache without pressure or failed idle detection");
    ++s.write_sequence;
    Check(!step(0, 0, 0).idle_writes, "returning writes did not reset idle detection");
    for (int i = 0; i < 20; ++i) {
        ++s.write_sequence;
        Check(!step(0, 0, 100).idle_writes,
              "writes inside an already-allocated arena looked idle");
    }
    s.reserved_bytes = 0;
    for (int i = 0; i < 40; ++i) s.cache_bytes = step(0, 0, 100).target_bytes;
    Check(s.cache_bytes == s.pipeline_bytes, "read-only pipeline stranded capacity");
    axiom::PipelineCachePolicy all_hits;
    s.cache_bytes = 0;
    for (int i = 0; i < 8; ++i) {
        s.now_ns += axiom::PipelineCachePolicy::kTickNs;
        s.read_requests += 100;
        Check(all_hits.Observe(s).target_bytes == 0, "floor-only hits speculatively grew cache");
    }
    axiom::PipelineCachePolicy light_writes;
    axiom::PipelineCachePolicy::Decision light;
    for (int i = 0; i < 8; ++i) {
        s.now_ns += axiom::PipelineCachePolicy::kTickNs;
        s.read_requests += 100; s.cache_misses += 100;
        s.admitted_bytes += 1u << 20;
        light = light_writes.Observe(s);
    }
    Check(light.target_bytes > 0, "light writes barred borrowing despite ample headroom");
}

void IdleTailPolicy() {
    using Policy = axiom::PipelineCachePolicy;
    using Mode = Policy::IdleTailPolicy;
    auto retain = [](Mode mode, size_t pipeline, size_t minimum, size_t tail,
                     bool records = true, bool full = false, bool forced = false) {
        return Policy::RetainIdleTail(mode, pipeline, minimum, tail, records, full, forced);
    };
    Check(retain(Mode::kRetainBounded, 608, 120, 360), "bounded tail was discarded");
    Check(!retain(Mode::kDrain, 608, 120, 360), "legacy drain policy retained a tail");
    Check(retain(Mode::kRetainBounded, 608, 120, 488), "exact successor headroom rejected");
    Check(!retain(Mode::kRetainBounded, 608, 120, 489), "tail stranded successor capacity");
    Check(!retain(Mode::kRetainBounded, 608, 120, 608), "full pipeline was pinned");
    Check(!retain(Mode::kRetainBounded, 120, 120, 120), "single-generation pipeline pinned");
    Check(!retain(Mode::kRetainBounded, 608, 120, 360, false), "empty tail retained");
    Check(!retain(Mode::kRetainBounded, 608, 120, 360, true, true), "full tail retained");
    Check(!retain(Mode::kRetainBounded, 608, 120, 360, true, false, true),
          "explicit flush boundary overridden");
    Check(!retain(Mode::kRetainBounded, 0, 120, 360) &&
          !retain(Mode::kRetainBounded, 608, 0, 360) &&
          !retain(Mode::kRetainBounded, 608, 120, 0), "invalid budget geometry retained");
}

void FacadeLifetime() {
    std::shared_ptr<Elastic> survivor;
    {
        Budget budget(4 * U, U, 4096);
        survivor = Elastic::Create(budget);
        survivor->SetTarget(2 * U, 0);
    }
    survivor->Reclaim(U);
    Check(survivor->GetStats().charged_bytes == U, "loan outlived its budget unsafely");
    survivor.reset();
}

void FailedDiscardKeepsChargeAndInvalidatesPages() {
    Budget budget(8 * U, U, 4096);
    auto active = budget.Reserve(2 * U);
    auto cache = Elastic::Create(budget);
    cache->SetTarget(6 * U, 0);
    const auto key = KeyInShard(5); const auto data = Contents(key);
    cache->Insert(key, data.data());
    fail_discard.store(true);
    bool failed = false;
    try { auto next = budget.Reserve(2 * U); }
    catch (const std::system_error&) { failed = true; }
    const auto state = budget.GetSnapshot();
    Check(failed && state.cache_reserved_bytes == 6 * U &&
          state.reserved_bytes == 2 * U && state.pending_memtables == 0,
          "failed reclaim lost a charge or left pending priority");
    Page output{};
    Check(!cache->Lookup(key, output.data()), "partially discarded page still hit");
    auto retry = budget.Reserve(2 * U);
    Check(retry.bytes() == 2 * U && budget.GetSnapshot().cache_reserved_bytes == 4 * U,
          "failed reclaim could not retry safely");
}
}

int main() {
    try {
        AccountingAndFloor(); OptionalZeroFloor(); CopyLifetimeAndIndependentProgress();
        CopiesDuringResize(); Policy(); IdleTailPolicy(); FacadeLifetime();
        FailedDiscardKeepsChargeAndInvalidatesPages();
        std::cout << "shared cache: floor, byte bounds, physical reclaim, independent progress, "
                     "concurrent copies, pressure policy and lifetimes passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; return 1;
    }
}
