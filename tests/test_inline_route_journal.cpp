// Exercise the private handoff itself, including its real routing consumers.
// The implementation is compiled into this test so the static-library linker
// does not extract a second compaction.cpp object. No production test API is
// needed. AXIOM_COMPACTION_IMPLEMENTATION also permits the captured version to
// run this exact regression without editing that frozen source.
#ifndef AXIOM_COMPACTION_IMPLEMENTATION
#define AXIOM_COMPACTION_IMPLEMENTATION "../src/compaction.cpp"
#endif
#include AXIOM_COMPACTION_IMPLEMENTATION

#include <future>

static void CheckHandoff(size_t workers, size_t mask_bytes, unsigned domain_bits) {
    using namespace axiom;
    constexpr size_t producers = 2;
    constexpr size_t slices_per_producer = 2;
    constexpr size_t records_per_slice = 64;
    constexpr size_t records = producers * slices_per_producer * records_per_slice;
    TRLMap map(uint64_t{1} << 18, 4, 5, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreated(0);
    if (mask_bytes == 2) map.NotifyBucketCreated(8);
    constexpr uint16_t destination = 15;
    map.NotifyBucketCreated(destination);
    std::vector<uint64_t> original(records);
    for (size_t i = 0; i < records; ++i)
        original[i] = UINT64_C(0x9e3779b97f4a7c15) * (i + 1);
    map.PutHashBatch(original.data(), original.size(), 0, std::string());
    if (mask_bytes == 2)
        map.PutHashBatch(original.data(), original.size(), 8, std::string());

    std::unique_ptr<CompactionRoutePipeline> pipeline;
    if (workers != 0) pipeline = std::make_unique<CompactionRoutePipeline>(workers);
    InlineRouteTransfer transfer;
    transfer.map = &map;
    transfer.route_pipeline = pipeline.get();
    if (pipeline) transfer.route_batch = pipeline->CreateBatch();
    for (uint16_t value = 0; value < (mask_bytes == 2 ? 9 : 1); ++value)
        transfer.input_values.push_back(value);
    transfer.routed_inputs.assign(transfer.input_values.size(), 1);
    transfer.output_value = destination;
    transfer.mask_bytes = mask_bytes;
    transfer.domain_bits = domain_bits;
    transfer.domains.resize(size_t{1} << domain_bits);
    transfer.task_target_bytes = records_per_slice * (8 + mask_bytes);

    std::array<std::vector<InlineRouteSlice>, producers> pending;
    uint64_t charged = 0;
    for (size_t p = 0; p < producers; ++p) {
        for (size_t s = 0; s < slices_per_producer; ++s) {
            InlineRouteSlice slice;
            const size_t begin = (p * slices_per_producer + s) * records_per_slice;
            slice.hashes.assign(original.begin() + begin,
                                original.begin() + begin + records_per_slice);
            // Bit0 and, for the wider mask, bit8 identify real contributors.
            slice.masks.assign(records_per_slice * mask_bytes, 1);
            charged += slice.hashes.capacity() * sizeof(uint64_t) +
                       slice.masks.capacity();
            pending[p].push_back(std::move(slice));
        }
    }
    // All allocation credit belongs to producer-owned records, exactly as in
    // the captured hang. Consumers must start without copying those records.
    transfer.journal_limit_bytes = charged;
    transfer.journal_bytes.store(charged);
    transfer.peak_journal_bytes.store(charged);
    transfer.transient_limit_bytes = 2 * charged + std::max<size_t>(1, workers) *
        (detail::kPublishedRadixFixedScratchBytes + mask_bytes * 8 * 24);
    if (pipeline) pipeline->AccountRouteMemory(charged, 0, 0);

    // Hold every consumer. Submission must still return, while the moved
    // allocations remain charged until their consumers actually finish.
    std::promise<void> release_consumers;
    const auto released = release_consumers.get_future().share();
    std::vector<std::promise<void>> consumer_started(workers);
    CompactionRoutePipeline::BatchHandle blockers;
    if (pipeline) {
        blockers = pipeline->CreateBatch();
        for (size_t i = 0; i < workers; ++i)
            pipeline->Submit(blockers, [&, i] {
                consumer_started[i].set_value();
                released.wait();
            });
        for (auto& started : consumer_started)
            if (started.get_future().wait_for(std::chrono::seconds(5)) !=
                std::future_status::ready) std::_Exit(1);
    }
    std::promise<void> start;
    const auto ready = start.get_future().share();
    std::array<std::future<void>, producers> tasks;
    for (size_t p = 0; p < producers; ++p)
        tasks[p] = std::async(std::launch::async, [&, p] {
            ready.wait();
            ScatterInlineSlices(transfer, pending[p], pending[p].size());
        });
    start.set_value();
    for (auto& task : tasks) {
        if (task.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            std::cerr << "FAIL: full producer journal cannot reach its consumers\n";
            std::cerr.flush();
            std::_Exit(1);
        }
        task.get();
    }
    if (pipeline) {
        if (transfer.journal_bytes.load() != charged ||
            pipeline->GetRouteMemoryStats().scratch_reserved_live_bytes != charged) {
            std::cerr << "FAIL: producer memory released before consumption\n";
            std::cerr.flush();
            std::_Exit(1);
        }
        release_consumers.set_value();
        pipeline->Wait(blockers);
    }
    FlushAndWaitInlineRoutes(transfer);
    if (transfer.journal_bytes.load() != 0 ||
        transfer.peak_journal_bytes.load() > charged ||
        transfer.peak_total_route_bytes.load() > transfer.transient_limit_bytes ||
        (pipeline && pipeline->GetRouteMemoryStats().scratch_reserved_live_bytes != 0) ||
        transfer.output_routes.load() != records ||
        transfer.removed_routes.load() != records * mask_bytes) {
        std::cerr << "FAIL: route count, release, or journal bound changed\n";
        std::exit(1);
    }
    for (uint64_t hash : original) {
        const auto values = map.GetByHash(hash);
        if (std::find(values.begin(), values.end(), destination) == values.end() ||
            std::find(values.begin(), values.end(), 0) != values.end() ||
            (mask_bytes == 2 && std::find(values.begin(), values.end(), 8) != values.end())) {
            std::cerr << "FAIL: moved route lost destination or retained source\n";
            std::exit(1);
        }
    }
}

int main() {
    CheckHandoff(2, 1, 1);
    CheckHandoff(2, 2, 8);
    CheckHandoff(0, 1, 1);
    CheckHandoff(0, 2, 8);
    std::cout << "full producer journal: progress, routes, and allocation bound PASS\n";
}
