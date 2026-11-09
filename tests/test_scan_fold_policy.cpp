#include "scan_fold_planner.h"
#include "rolling_fold_policy.h"

#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
using Target = axiom::ScanFoldPolicy::Target;

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "scan fold policy: " << message << '\n';
        std::exit(1);
    }
}

struct Fixture {
    axiom::ScanFoldPolicy policy;
    axiom::ScanFoldPolicy::Sample sample;
    explicit Fixture(axiom::OptionalCompactionMode mode = axiom::OptionalCompactionMode::kPaced)
        : policy(mode) {
        sample.now_ns = 1;
        sample.cpu_count = 8;
        policy.Observe(sample);
    }
    void Step(uint64_t scans = 1000, uint64_t gets = 0, uint64_t fanout = 4,
              uint64_t wave_ns = 100000, uint32_t cores = 1, bool merging = false,
              bool cached = false, uint64_t pages_per_run = 2,
              uint64_t point_ns = 0, bool timing = true) {
        sample.now_ns += 1000000000ull;
        sample.scans += scans;
        sample.gets += gets;
        sample.runs += scans * fanout;
        sample.pages += scans * fanout * pages_per_run;
        sample.get_pages += gets;
        sample.scan_io_pages += cached ? 0 : scans * fanout * pages_per_run;
        sample.scan_io_ops += cached ? 0 : scans;
        sample.scan_io_ns += cached || !timing ? 0 : scans * wave_ns;
        sample.get_io_pages += gets;
        sample.get_io_ops += gets;
        sample.get_io_ns += timing ? gets * (point_ns ? point_ns : wave_ns) : 0;
        sample.process_cpu_ns += uint64_t{cores} * 1000000000ull;
        sample.merge_active = merging;
        policy.Observe(sample);
    }
};

void NoUnproductiveWork() {
    Fixture point, idle, no_fanout, cached, point_heavy;
    for (int i = 0; i < 10; ++i) {
        point.Step(0, 1000000);
        idle.Step(0, 0);
        no_fanout.Step(1000, 0, 1);
        cached.Step(1000, 0, 4, 100000, 1, false, true);
        point_heavy.Step(1000, 1000000);
    }
    Require(!point.policy.Eligible(), "point reads admitted optional compaction");
    Require(!idle.policy.Eligible(), "idle time admitted optional compaction");
    Require(!no_fanout.policy.Eligible(), "single-run scans claimed nonexistent fan-out benefit");
    Require(!cached.policy.Eligible(), "cache-resident scans admitted device work");
    Require(!point_heavy.policy.CanStart({5000, 1}), "point pressure did not defer optional work");
    const Target choices[] = {{100, 3}, {10000, 8}};
    Require(point.policy.Select(choices, 2) == 2, "point-only selection returned a target");
}

void PendingScansRemainDemandWhileGetsStillCompete() {
    Fixture f;
    for (size_t i = 0; i < 8; ++i) f.Step();
    const double demand = f.policy.ScanPressure();
    const double relief = f.policy.ReliefBytesPerSecond({5000, 3});
    f.sample.outstanding_scan_transfers = 64;
    f.Step(0, 0, 4, 100000, 1, true);
    Require(f.policy.ScanPressure() == demand &&
            f.policy.ReliefBytesPerSecond({5000, 3}) == relief,
            "waiting physical scans erased their own pressure signal");
    f.Step(0, 1000000, 4, 100000, 1, true);
    Require(f.policy.ScanPressure() == demand && f.policy.OptionalIoShare() < 0.01 &&
            !f.policy.Eligible(),
            "pending scans overrode rising Get pressure");
    f.sample.outstanding_scan_transfers = 0;
    f.Step(0, 1000000, 4, 100000, 1, true);
    Require(f.policy.ScanPressure() == 0 && f.policy.ScanRate() == 0,
            "drained scans retained old demand");
}

void HysteresisWithoutCreditsOrDemandAge() {
    Fixture f;
    f.Step();
    Require(!f.policy.Eligible(), "one healthy sample bypassed confirmation");
    f.Step();
    Require(f.policy.Eligible(), "useful scan pressure never became eligible");
    Require(!f.policy.CanStart({0, 1}) && !f.policy.CanStart({1, 0}), "invalid candidate accepted");
    const Target choices[] = {{5000, 1}, {24000000, 6}};
    const double before = f.policy.ScanRate();
    Require(f.policy.Select(choices, 2) == 0, "cheaper relief was not preferred");
    // Upper work completed: its target vanishes from the NEXT snapshot, without
    // mutating the controller or starting a new observation/waiting interval.
    Require(f.policy.Select(choices + 1, 1) == 0 && f.policy.ScanRate() == before,
            "finishing upper work erased pressure or required another waiting period");
    ++f.sample.geometry_epoch;
    f.Step();
    Require(f.policy.CanStart(choices[1]), "reindexing tiers erased global pressure");
    f.Step(0, 1000000);
    Require(!f.policy.Eligible() && f.policy.ScanRate() == 0,
            "old scan pressure survived switch to point reads");
    f.Step();
    Require(!f.policy.Eligible(), "demand return bypassed confirmation");
    f.Step();
    Require(f.policy.Eligible(), "returning scan pressure stayed disabled");
}

void HeadroomAndCounterReset() {
    Fixture cpu, service;
    for (int i = 0; i < 8; ++i) { cpu.Step(); service.Step(); }
    cpu.Step(1000, 0, 4, 100000, 8);
    Require(!cpu.policy.Eligible(), "CPU-saturated scans admitted extra work");
    for (int i = 0; i < 60; ++i) service.Step(1000, 0, 4, 1000000, 1, true);
    Require(!service.policy.Eligible() && service.policy.ScanServiceRatio() > 8,
            "merge interference became the healthy baseline");
    service.Step();
    Require(!service.policy.Eligible(), "service recovery bypassed confirmation");
    service.Step();
    Require(service.policy.Eligible(), "healthy service could not recover");
    // A larger wave must not teach an artificially low per-page service floor.
    for (int i = 0; i < 4; ++i) service.Step(1000, 0, 4, 100000, 1, false, false, 64);
    service.Step(); service.Step();
    Require(service.policy.Eligible(), "scan length change poisoned service baseline");
    service.sample.scans = 0;
    service.sample.now_ns += 1000000000ull;
    service.policy.Observe(service.sample);
    Require(!service.policy.Eligible() && service.policy.ScanRate() == 0,
            "counter epoch reset retained invalid policy state");
    Require(!service.policy.NeedsSample(service.sample.now_ns + 1000),
            "control-plane sample interval not enforced");
    service.sample.now_ns = 1;
    service.policy.Observe(service.sample);
    Require(!service.policy.Eligible(), "clock reversal retained eligibility");

    Fixture workload_switch;
    for (int i = 0; i < 4; ++i) workload_switch.Step(0, 1000);
    for (int i = 0; i < 10; ++i) workload_switch.Step(1000, 500, 4, 170000);
    Require(workload_switch.policy.Eligible(), "old request mix permanently disabled useful scans");
}

void FullScalePressureAndNoSizeCeiling() {
    // E's first window: ~33K scans/s consulting 17 runs. Both 14 GB and 98 GB
    // choices qualify promptly. Cost ranks them, not an evidence-age timer.
    Fixture scans, competing_points;
    for (int i = 0; i < 2; ++i) {
        scans.Step(33250, 0, 17, 1000000, 6);
        competing_points.Step(33250, 33250 * 34, 17, 1000000, 6);
    }
    const Target jobs[] = {{3500000, 7}, {24000000, 6}};
    Require(scans.policy.CanStart(jobs[0]) && scans.policy.CanStart(jobs[1]),
            "scan pressure still encounters a job-size waiting gate");
    Require(scans.policy.Select(jobs, 2) == 0, "global comparison ignored work efficiency");
    Require(scans.policy.Select(jobs + 1, 1) == 0, "upper completion starved lower coalescing");
    Require(competing_points.policy.Select(jobs, 2) == 2,
            "competing point pressure did not defer the same choices");
}

void ForegroundTrafficNotWaitTime() {
    Fixture scan_waits, point_waits, untimed;
    for (int i = 0; i < 10; ++i) {
        // Identical foreground traffic, opposite waiting-time distributions.
        // Stable service baselines: only the old demand formula differed.
        scan_waits.Step(1000, 1000, 4, 1000000, 1, false, false, 2, 100000);
        point_waits.Step(1000, 1000, 4, 100000, 1, false, false, 2, 1000000);
        untimed.Step(1000, 1000, 4, 100000, 1, false, false, 2, 100000, false);
    }
    Require(scan_waits.policy.ScanPressureShare() > 0.7 &&
                scan_waits.policy.ScanPressureShare() == point_waits.policy.ScanPressureShare() &&
                scan_waits.policy.ScanPressureShare() == untimed.policy.ScanPressureShare(),
            "identical traffic changed demand when I/O wait times changed");
    Require(scan_waits.policy.CanStart({5000, 1}) && point_waits.policy.CanStart({5000, 1}) &&
                untimed.policy.CanStart({5000, 1}), "wait time vetoed byte-funded relief");
    Require(scan_waits.policy.ScanPressure() == 8000.0 * 4096 &&
                scan_waits.policy.PointPressure() == 1000.0 * 4096 &&
                scan_waits.policy.GetRate() == 1000,
            "foreground pressure is not measured in actual bytes/second");
    scan_waits.Step(1000, 1000000, 4, 1000000, 1, false, false, 2, 100000);
    Require(!scan_waits.policy.CanStart({5000, 1}), "rising point pressure was not recognized immediately");
    scan_waits.Step(0, 1000000);
    Require(!scan_waits.policy.Eligible(), "point-only switch retained scan pressure");
}

void WritePressureFundsResidentCost() {
    Fixture f;
    const Target expensive{2000000, 1, 10000, true}; //200x total rewrite amplification.
    for (int i = 0; i < 4; ++i) f.Step(10000, 0, 6);
    Require(f.policy.CanFundRewrite(expensive) && f.policy.CanStart(expensive),
            "scan-only pressure could not fund an expensive upper rewrite");
    Require(f.policy.OptionalIoShare() > 0.99, "uncontended optional I/O capped");
    f.sample.writes += 10000;
    f.sample.write_bytes += 1000000;
    f.Step(10000, 0, 6);
    Require(f.policy.WriteRate() == 10000 && f.policy.WriteBytesPerSecond() == 1000000 &&
                !f.policy.CanStart(expensive),
            "rising writes did not immediately counterbalance repeated resident work");
    Require(f.policy.OptionalIoShare() > 0.99,
            "hypothetical repeated rewrites throttled an already-admitted E-like job");
    const Target substantial{2000000, 1, 500000, true};
    Require(f.policy.CanStart(substantial), "substantial batch inherited tiny-batch cost");
    for (int i = 0; i < 12; ++i) f.Step(10000, 0, 6);
    Require(f.policy.CanStart(expensive), "released write pressure permanently blocked scans");
    // Get traffic discounts scan savings; it is not itself rewrite work.
    // Keep a real marginal rewrite cost when testing that counterbalance.
    f.sample.writes += 1000; f.sample.write_bytes += 200000;
    f.Step(10000, 20000, 6);
    Require(f.policy.Eligible() && !f.policy.CanStart(expensive),
            "competing point bytes did not constrain a low-benefit expensive job");
    f.sample.write_pressure_pct = 100;
    f.Step(10000, 0, 6);
    Require(!f.policy.CanStart(substantial) && f.policy.OptionalIoShare() == 0,
            "pending write-drain pressure admitted optional I/O");
    f.sample.write_pressure_pct = 0;
    f.Step(0, 0);
    Require(f.policy.OptionalIoShare() == 1 && !f.policy.Eligible(),
            "idle completion was blocked or idle traffic started a new job");
    Require(!f.policy.CanFundRewrite({1, 1, UINT64_MAX}), "invalid rewrite shape accepted");

    Fixture runtime;
    for (int i=0;i<4;++i) runtime.Step(10000,0,6);
    const double scan_only = runtime.policy.OptionalIoShare();
    runtime.Step(10000,20000,6);
    Require(runtime.policy.OptionalIoShare() < scan_only && runtime.policy.OptionalIoShare() > 0,
            "competing Gets did not reduce execution share");
    runtime.sample.writes += 10000000; runtime.sample.write_bytes += 1000000000;
    runtime.Step(10000,0,6);
    Require(runtime.policy.OptionalIoShare() < 0.20 &&
        std::abs(runtime.policy.OptionalIoShare() - 491520000.0 / 2491520000.0) < 1e-12,
            "substantial actual write traffic did not reduce execution share");
    runtime.Step(0,10000,6);
    Require(runtime.policy.OptionalIoShare() == 0, "point-only transition retained optional concurrency");
}

void GeometricBatchesMustPayRecurringWork() {
    Fixture mixed, scans;
    for (int i = 0; i < 6; ++i) {
        mixed.sample.writes += 28000; mixed.sample.write_bytes += 5000000;
        mixed.Step(6000, 166000, 12, 100000, 1, false, false, 8);
        scans.sample.writes += 28000; scans.sample.write_bytes += 5000000;
        scans.Step(95000, 0, 12, 100000, 1, false, false, 8);
    }
    // Observed baseline first final-step resident fold. It passed a geometric
    // check but its recurring bytes exceeded even the total removable scan
    // traffic. False must no longer mean "skip the economic check".
    const Target small_batch{2 * (6286990ull + 465721ull), 2, 465721, false};
    Require(mixed.policy.Eligible() && !mixed.policy.CanStart(small_batch),
            "geometric resident batch bypassed recurring rewrite cost");
    Require(scans.policy.CanStart(small_batch),
            "scan-heavy traffic cannot fund the same useful coalescence");
    Require(mixed.policy.CanStart({24000000, 2, 6000000, false}),
            "a substantial incoming batch inherited tiny-batch amplification");
    const Target marginal{14000000, 2, 2000000, false};
    Require(mixed.policy.CanStart(marginal), "mixed positive-net-benefit target rejected");
    mixed.sample.writes += 28000; mixed.sample.write_bytes += 5000000;
    mixed.Step(6000, 446000, 12, 100000, 1, false, false, 8);
    Require(mixed.policy.Eligible() && !mixed.policy.CanStart(marginal),
            "rising Get competition did not reduce affordable rewrite work");
    Require(mixed.policy.OptionalIoByteRate().has_value() &&
                *mixed.policy.OptionalIoByteRate() > 0 && !scans.policy.OptionalIoByteRate(),
            "mixed byte rate or scan-only path changed incorrectly");
    mixed.sample.write_pressure_pct = 100;
    mixed.Step(6000, 166000, 12, 100000, 1, false, false, 8);
    Require(mixed.policy.OptionalIoByteRate().has_value() &&
                *mixed.policy.OptionalIoByteRate() == 0,
            "backlog returned unrestricted byte rate");
    mixed.Step(0, 166000);
    Require(!mixed.policy.OptionalIoByteRate(), "point-only completion policy changed");
}

void SelectableModesPreserveTheirEquations() {
    using Mode = axiom::OptionalCompactionMode;
    Require(axiom::ScanFoldPolicy{}.mode() == Mode::kLegacy, "legacy default changed");
    Fixture legacy(Mode::kLegacy), paced(Mode::kPaced);
    for (auto* f : {&legacy, &paced}) {
        for (int i = 0; i < 6; ++i) {
            f->sample.writes += 28000; f->sample.write_bytes += 5000000;
            f->Step(6000, 166000, 12, 100000, 1, false, false, 8);
        }
    }
    const Target geometric{2 * (6286990ull + 465721ull), 2, 465721, false};
    Require(legacy.policy.CanStart(geometric) && !paced.policy.CanStart(geometric),
            "legacy geometry exemption or paced recurring cost changed");
    Require(!legacy.policy.OptionalIoByteRate() && paced.policy.OptionalIoByteRate(),
            "mode failed to select concurrency-only versus issued-byte pacing");
    for (const Target t : {geometric, Target{14000000, 2, 2000000, true},
                          Target{24000000, 2, 6000000, true}}) {
        Require(legacy.policy.CanFundRewrite(t) ==
            (legacy.policy.ReliefBytesPerSecond(t) > legacy.policy.PointPressure() +
             legacy.policy.RepeatedRewriteBytesPerSecond(t)), "legacy funding equation changed");
        Require(paced.policy.CanFundRewrite(t) ==
            (paced.policy.ReliefBytesPerSecond(t) * paced.policy.OptionalIoShare() >
             paced.policy.RepeatedRewriteBytesPerSecond(t)), "paced funding equation changed");
    }
    for (auto* f : {&legacy, &paced}) {
        const auto mode = f->policy.mode();
        auto copy = f->policy;
        Require(copy.mode() == mode, "snapshot lost mode");
        f->sample.scans = 0; f->sample.now_ns += 1000000000ull;
        f->policy.Observe(f->sample);
        Require(f->policy.mode() == mode && !f->policy.Eligible(), "counter reset lost mode");
        f->sample.now_ns = 1; f->policy.Observe(f->sample);
        Require(f->policy.mode() == mode, "clock reset lost mode");
    }
    using Escape = axiom::OptionalCompactionEscape;
    using axiom::OptionalCompactionProgressEscape;
    for (Mode mode : {Mode::kLegacy, Mode::kPaced}) {
        Require(OptionalCompactionProgressEscape(mode, true, false, false, false, false) == Escape::kClose &&
            OptionalCompactionProgressEscape(mode, false, false, true, false, false) == Escape::kFeeder,
            "close or actual feeder cannot drain");
        Require(OptionalCompactionProgressEscape(mode, false, false, false, true, false) ==
            (mode == Mode::kLegacy ? Escape::kLegacyMaintenance : Escape::kNone),
            "unrelated job escaped paced admission or legacy behavior lost");
        Require(OptionalCompactionProgressEscape(mode, false, false, false, false, true) ==
            (mode == Mode::kLegacy ? Escape::kLegacyMaintenance : Escape::kNone),
            "unrelated backlog escaped paced admission or legacy behavior lost");
        Require(OptionalCompactionProgressEscape(mode, false, true, false, false, false) ==
            (mode == Mode::kPaced ? Escape::kGeometry : Escape::kNone),
            "geometry dependency behavior changed");
    }
}

void MixedTrafficAndNecessaryScanPayload() {
    Fixture mixed, long_scan, short_scan;
    for (int i = 0; i < 10; ++i) {
        // Six Gets per scan; waves batch17runs. Long Get waits must not hide
        // the16 removable startup pages per scan (the observed5B failure).
        mixed.Step(35000, 210000, 17, 400000, 1, false, false, 1, 350000);
        short_scan.Step(1000, 4000, 4, 100000, 1, false, false, 1);
        long_scan.Step(1000, 4000, 4, 100000, 1, false, false, 64);
    }
    Require(mixed.policy.CanStart({3500000, 7}) && mixed.policy.CanStart({24000000, 6}),
            "mixed foreground byte traffic still failed to engage coalescing");
    Require(long_scan.policy.ReliefPerWorkPage({5000, 2}) ==
                    short_scan.policy.ReliefPerWorkPage({5000, 2}) &&
                long_scan.policy.ScanReadBytesPerSecond() ==
                    64 * short_scan.policy.ScanReadBytesPerSecond(),
            "necessary continuation payload was credited as removable fan-out");
    Require(!short_scan.policy.Eligible() && long_scan.policy.Eligible(),
            "actual foreground byte mix did not affect admission independently of benefit");
    // More bytes per point operation must change pressure even at fixed counts.
    mixed.sample.now_ns += 1000000000ull;
    mixed.sample.scans += 35000;
    mixed.sample.gets += 210000;
    mixed.sample.runs += 35000 * 17;
    mixed.sample.pages += 35000 * 17;
    mixed.sample.scan_io_pages += 35000 * 17;
    mixed.sample.get_io_pages += 210000 * 8;
    mixed.policy.Observe(mixed.sample);
    Require(!mixed.policy.Eligible(), "point byte-size increase was ignored at fixed operation ratio");
}

size_t BestTier(const axiom::ScanFoldPolicy& policy, const std::vector<axiom::ScanFoldPlan>& plans) {
    std::vector<Target> targets;
    for (const auto& plan : plans) targets.push_back(plan.target);
    const size_t best = policy.Select(targets.data(), targets.size());
    return best == plans.size() ? SIZE_MAX : plans[best].source_tier;
}

void WholeTopologyAndResidentCost() {
    Fixture f;
    f.Step(1000, 0, 10); f.Step(1000, 0, 10);
    std::vector<axiom::ScanFoldLevel> levels(5);
    levels[1] = {360, 120, 4, true, true, false};
    levels[2] = {200, 70, 3, true, true, true};
    levels[3] = {1400, 400, 2, true, true, false};
    levels[4] = {10000, 10000, 1, true, false, false};
    auto plans = axiom::PlanScanFolds(levels, 2);
    Require(plans.size() == 2 && plans[0].source_tier == 1 && plans[1].source_tier == 2,
            "planner skipped a legal tier or made the bottom optional");
    Require(plans[1].grow_resident && plans[1].target.work_pages == 1200 &&
                plans[1].target.removed_runs == 3, "resident rewrite was omitted from price or benefit");
    Require(BestTier(f.policy, plans) == 1, "global ranking omitted the young resident cost");
    // t2 is full: the apparently cheap t1 job cannot run. t2 can replace the
    // young value even when t3 is also full, without a third logical value.
    levels[1].output_has_room = false;
    levels[2].output_has_room = false;
    plans = axiom::PlanScanFolds(levels, 2);
    Require(plans.size() == 1 && plans[0].grow_resident && BestTier(f.policy, plans) == 2,
            "full destination hid the best legal stable-value replacement");
    // Completion changes topology, not pressure history.
    levels[1].output_has_room = true;
    levels[2].runs = 0;
    plans = axiom::PlanScanFolds(levels, 2);
    Require(BestTier(f.policy, plans) == 1, "new topology was not reranked immediately");
    levels[1].complete = false;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "incomplete metadata was priced as complete");
}

void L0CompetesAndInvalidTopology() {
    Fixture f;
    f.Step(1000, 0, 10); f.Step(1000, 0, 10);
    // Two existing physical L0 runs, plus the flush and final promotion. The
    // active memtable was not an existing disk run: relief is N-1, not N.
    const Target targets[] = {{2 * 100 + 3 * 10, 2 - 1}, {600, 4}};
    Require(f.policy.Select(targets, 2) == 1, "L0 close bypassed a better deeper target");
    Require(f.policy.Select(nullptr, 0) == 0, "empty topology returned a target");
    std::vector<axiom::ScanFoldLevel> levels(4);
    levels[1] = {100, 50, 2, true, false, true};
    levels[2] = {1000, 900, 2, true, true, false};
    levels[3] = {1000, 1000, 1, true, false, false};
    Require(axiom::PlanScanFolds(levels, 2).empty(), "unamortized resident bypassed full destination");
    levels[1].output_has_room = true;
    auto plans = axiom::PlanScanFolds(levels, 2);
    Require(plans.size() == 1 && !plans[0].grow_resident && plans[0].target.work_pages == 200,
            "ordinary promotion was rejected despite available capacity");
    levels[1].pages = UINT64_MAX;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "work-page overflow became a cheap target");
    levels[1].pages = 100;
    levels[1].runs = 1;
    Require(axiom::PlanScanFolds(levels, 0).empty(), "single run claimed fan-out relief");
}

void BottomSourceBalanceCannotBorrowGiantMass() {
    // Record counts stand in for proportional payload pages. Both observed
    // giant sources alone pass the old aggregate-to-bottom test.
    struct Geometry { uint64_t bottom, older, young; };
    for (const auto geometry : {
             Geometry{2817605504, 2182409485, 9239121}, // November E.
             Geometry{3109000000, 1863000000, 35400000}, // September B.
             Geometry{3109000000, 1861000000, 48000000}}) {
        for (const auto mode : {axiom::OptionalCompactionMode::kLegacy,
                                axiom::OptionalCompactionMode::kPaced}) {
            Fixture pressure(mode);
            pressure.Step(100000, 0, 8);
            pressure.Step(100000, 0, 8);
            std::vector<axiom::ScanFoldLevel> levels(4);
            auto& source = levels[2];
            source.pages = geometry.older + geometry.young;
            source.youngest_pages = geometry.young;
            source.largest_pages = geometry.older;
            source.runs = source.fanout = 2;
            source.complete = source.bottom_fold_legal = true;
            levels[3] = {geometry.bottom, geometry.bottom, 1, true};
            Require(axiom::PlanScanFolds(levels, 2, true, &pressure.policy).empty(),
                    "tiny sibling borrowed giant source mass to rewrite bottom");
            // Same total data and scan pressure, now genuinely accumulated
            // siblings. The fix must not ban large, useful scan merges.
            source.youngest_pages = source.pages / 2;
            source.largest_pages = source.pages - source.youngest_pages;
            Require(axiom::PlanScanFolds(levels, 2, true, &pressure.policy).size() == 1,
                    "balanced sources with identical total mass lost bottom progress");
        }
    }
}

void BottomCompetesWithFullCost() {
    Fixture f, points;
    f.Step(1000, 0, 8); f.Step(1000, 0, 8);
    points.Step(0, 1000000); points.Step(0, 1000000);
    std::vector<axiom::ScanFoldLevel> levels(5);
    levels[1] = {2000, 1000, 2, true, true, false};
    levels[2] = {4000, 1000, 4, true, true, false};
    levels[3] = {6000, 2500, 2, true, false, false, true};
    levels[3].largest_pages = 3500;
    levels[3].fanout = 2;
    levels[4] = {10000, 10000, 1, true, false, false};
    auto plans = axiom::PlanScanFolds(levels, 2);
    Require(plans.size() == 3 && plans.back().source_tier == 3 &&
                plans.back().target.work_pages == 32000 &&
                plans.back().target.removed_runs == 2 && !plans.back().grow_resident,
            "bottom fold omitted resident bytes, removed runs, or full-destination legality");
    Require(BestTier(f.policy, plans) == 2, "large bottom rewrite preempted cheaper scan relief");
    Require(BestTier(points.policy, plans) == SIZE_MAX, "full penultimate tier overcompacted point traffic");
    levels[2] = {};
    plans = axiom::PlanScanFolds(levels, 2);
    Require(BestTier(f.policy, plans) == 1, "bottom shortcut skipped another cheaper target");
    levels[1] = {};
    plans = axiom::PlanScanFolds(levels, 2);
    Require(plans.size() == 1 && BestTier(f.policy, plans) == 3,
            "bottom target disappeared after cheaper work completed");
    ++f.sample.geometry_epoch; // Normal bottom deepening reindexes the SAME cohort.
    f.Step(1000, 0, 8);
    Require(BestTier(f.policy, plans) == 3, "geometry boundary reset bottom-fold pressure");

    levels[3].pages = 4999;
    levels[3].largest_pages = 2500;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "tiny penultimate mass triggered a whole-bottom rewrite");
    levels[3].pages = 5000;
    Require(axiom::PlanScanFolds(levels, 2).size() == 1, "geometric mass boundary was rounded incorrectly");
    levels[3].runs = 1;
    Require(axiom::PlanScanFolds(levels, 0).empty(), "one arrival bypassed the full-cohort guard");
    levels[3].runs = 2;
    levels[3].bottom_fold_legal = false;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "unsafe ownership or recency admitted a bottom fold");
    levels[3].bottom_fold_legal = true;
    levels[4].complete = false;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "partial bottom snapshot was priced as complete");
    levels[4].complete = true;
    levels[4].runs = 2;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "interrupted bottom recovery became optional work");
    levels[4].runs = 1;
    levels[4].pages = UINT64_MAX;
    levels[3].pages = UINT64_MAX;
    Require(axiom::PlanScanFolds(levels, 2).empty(), "bottom total cost overflow became cheap");
    Require(!axiom::ScanBottomFoldAmortized(0, 2, 1, 2) &&
                !axiom::ScanBottomFoldAmortized(1, 0, 1, 2) &&
                !axiom::ScanBottomFoldAmortized(UINT64_MAX, UINT64_MAX / 2, UINT64_MAX / 4, 2) &&
                axiom::ScanBottomFoldAmortized(UINT64_MAX, UINT64_MAX / 2 + 1, UINT64_MAX / 4 + 1, 2),
            "bottom mass bound overflowed or rounded down");
    Require(!axiom::ScanBottomFoldAmortized(100, 59, 40, 2) &&
                axiom::ScanBottomFoldAmortized(100, 60, 40, 2) &&
                !axiom::ScanBottomFoldAmortized(100, 61, 41, 2) &&
                axiom::ScanBottomFoldAmortized(100, 62, 41, 2) &&
                !axiom::ScanBottomFoldAmortized(100, 60, 0, 2) &&
                !axiom::ScanBottomFoldAmortized(100, 60, 60, 2) &&
                !axiom::ScanBottomFoldAmortized(100, 60, 40, 0),
            "source sibling batch boundary, rounding, or missing geometry admitted bottom work");
}
void RollingBottomDoesNotRewriteResidents() {
    std::vector<axiom::ScanFoldLevel> levels(4);
    levels[1] = {100, 50, 2, true, true, true};
    levels[2] = {200, 100, 2, true, true, false, true};
    levels[3] = {10000, 10000, 1, true, false, false};
    auto plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 2 && !plans[0].grow_resident && !plans[1].grow_resident &&
                plans[0].target.work_pages == 200 && plans[1].target.work_pages == 400 &&
                plans[1].target.removed_runs == 1,
            "rolling tier priced or selected a resident rewrite");
    levels[3].runs = 2;
    levels[2].output_has_room = false;
    plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 1 && plans[0].source_tier == 1,
            "optional scan work bypassed rolling bottom's capacity");
}

void RollingOversizedOptionalPricesResident() {
    std::vector<axiom::ScanFoldLevel> levels(3);
    levels[1] = {400, 100, 4, true, true};
    levels[2] = {100, 100, 1, true, false};
    levels[1].oversized_resident_legal = true;
    auto plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 1 && plans[0].source_tier == 1 &&
                plans[0].grow_resident && plans[0].target.work_pages == 1000 &&
                plans[0].target.removed_runs == 4 &&
                plans[0].target.incoming_pages == 400 &&
                plans[0].target.requires_pressure_funding,
            "optional oversized fold omitted its resident or scan funding");
    Fixture traffic;
    for (int i = 0; i != 2; ++i) {
        traffic.sample.writes += 10000000;
        traffic.sample.write_bytes += 1000000000;
        traffic.Step();
    }
    plans = axiom::PlanScanFolds(levels, 2, false, &traffic.policy);
    Require(traffic.policy.Eligible() && plans.size() == 1 &&
                !traffic.policy.CanStart(plans.front().target) &&
                traffic.policy.CanStart({800, 3}),
            "unfunded combined fold offered the cheaper ordinary fallback");
    levels[1].runs = 1;
    Require(axiom::PlanScanFolds(levels, 2, false).size() == 1 &&
                axiom::PlanScanFolds(levels, 3, false).empty(),
            "oversized fold minimum inputs ignored its resident");
    levels[1].runs = 4;
    for (int invalid = 0; invalid != 5; ++invalid) {
        auto bad = levels;
        if (invalid == 0) bad[1].pages = 399;
        if (invalid == 1) bad[2].complete = false;
        if (invalid == 2) bad[2].runs = 2;
        if (invalid == 3) bad[1].output_has_room = false;
        if (invalid == 4) bad[1].pages = UINT64_MAX;
        Require(axiom::PlanScanFolds(bad, 2, false).empty(),
                "invalid combined fold fell back to an underpriced sibling");
    }
    levels[1].oversized_resident_legal = false;
    plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 1 && !plans[0].grow_resident &&
                plans[0].target.work_pages == 800 && plans[0].target.removed_runs == 3,
            "disabled resident optimization changed ordinary promotion");
}

void RollingRelativeSizing() {
    using axiom::ShouldGrowResidentByIncomingSize;
    // Measured A regression: seven source runs contain 9,678,055 pages;
    // their full eight-run output already matches the 11,060,416-page
    // resident. A larger next-tier reference must not force its rewrite.
    Require(!ShouldGrowResidentByIncomingSize(9678055, 7, 8, 11060416),
            "normal-sized resident rewritten to satisfy a deeper size target");
    Require(ShouldGrowResidentByIncomingSize(800, 8, 8, 100) &&
            !ShouldGrowResidentByIncomingSize(800, 8, 8, 400) &&
            !ShouldGrowResidentByIncomingSize(800, 8, 8, 800),
            "upstream-sized resident and half-sized output were not distinguished");
    Require(ShouldGrowResidentByIncomingSize(700, 7, 8, 282) &&
            !ShouldGrowResidentByIncomingSize(700, 7, 8, 283) &&
            ShouldGrowResidentByIncomingSize(300, 3, 4, 199) &&
            !ShouldGrowResidentByIncomingSize(300, 3, 4, 200) &&
            !ShouldGrowResidentByIncomingSize(300, 3, 4, 201),
            "strict geometric boundary or partial-batch projection is wrong");
    // Actual v23 load decisions: two modest size differences must stay
    // separate; the much smaller residents remain eligible for growth.
    Require(!ShouldGrowResidentByIncomingSize(1212444, 7, 8, 701973) &&
            !ShouldGrowResidentByIncomingSize(9763199, 7, 8, 5636657) &&
            ShouldGrowResidentByIncomingSize(6062207, 4, 4, 1423322) &&
            ShouldGrowResidentByIncomingSize(48580649, 4, 4, 13015998),
            "measured resident rewrites do not follow their size scales");
    Require(ShouldGrowResidentByIncomingSize(UINT64_MAX, 8, 8, UINT64_MAX / 4) &&
            !ShouldGrowResidentByIncomingSize(UINT64_MAX, 8, 8, UINT64_MAX / 2) &&
            !ShouldGrowResidentByIncomingSize(UINT64_MAX, 8, 8, UINT64_MAX) &&
            !ShouldGrowResidentByIncomingSize(UINT64_MAX, UINT32_MAX, UINT32_MAX, UINT64_MAX),
            "incoming size comparison overflows");
    // UINT64_MAX is divisible by 65535. K=65535^2 and N=K put this
    // full-width resident exactly on the boundary, beyond 128-bit products.
    constexpr uint32_t large_fanout = uint32_t{65535} * 65535;
    constexpr uint64_t large_midpoint = UINT64_MAX / 65535;
    Require(ShouldGrowResidentByIncomingSize(UINT64_MAX, large_fanout,
                large_fanout, large_midpoint - 1) &&
            !ShouldGrowResidentByIncomingSize(UINT64_MAX, large_fanout,
                large_fanout, large_midpoint) &&
            !ShouldGrowResidentByIncomingSize(UINT64_MAX, large_fanout,
                large_fanout, large_midpoint + 1),
            "full-width geometric tie or adjacent comparison rounded");
    for (uint32_t k = 2; k <= 8; ++k)
        for (uint32_t n = 1; n <= k; ++n)
            for (uint64_t i = 1; i <= 32; ++i)
                for (uint64_t r = 1; r <= 32; ++r)
                    Require(ShouldGrowResidentByIncomingSize(i, n, k, r) ==
                            (r*r*n*n < i*i*k), "geometric comparison disagrees with bounded exact arithmetic");
    Require(!ShouldGrowResidentByIncomingSize(0, 8, 8, 1) &&
            !ShouldGrowResidentByIncomingSize(800, 0, 8, 100) &&
            !ShouldGrowResidentByIncomingSize(800, 9, 8, 100) &&
            !ShouldGrowResidentByIncomingSize(800, 1, 1, 100) &&
            !ShouldGrowResidentByIncomingSize(800, 8, 8, 0),
            "invalid source or resident gained a mandatory growth job");
    using axiom::ShouldGrowRollingPreterminal;
    // Observed record counts stand in for proportional payload pages here.
    Require(ShouldGrowRollingPreterminal(2743317264, 47760512, 8521679, 4, 4),
            "47.76M cohort still triggers a 4.994B bottom rewrite");
    Require(ShouldGrowRollingPreterminal(4994242408, 67608891, 16084109, 4, 4),
            "67.61M cohort still triggers the second bottom rewrite");
    Require(!ShouldGrowRollingPreterminal(4000, 4000, 1000, 4, 4),
            "substantial full cohort cannot promote");
    Require(ShouldGrowRollingPreterminal(4000, 1200, 200, 2, 4) &&
            !ShouldGrowRollingPreterminal(4000, 2000, 1000, 2, 4),
            "per-run target does not govern the next sibling");
    Require(ShouldGrowRollingPreterminal(UINT64_MAX, 16, 4, 4, 4) &&
            !ShouldGrowRollingPreterminal(UINT64_MAX, UINT64_MAX, 4, 4, 4),
            "mass comparison overflow");
    Require(!axiom::RollingGrowthAmortized(249, 1000, 4) &&
            axiom::RollingGrowthAmortized(250, 1000, 4), "optional growth not amortized");
    // Actual full-scale wait: eight runs contained21.5% of the resident,
    // so the fraction alone hid the only available complete feeder cohort.
    using axiom::RollingGrowthScanBatchReady;
    Require(!RollingGrowthScanBatchReady(847413, 3944402, 4, 7, 8) &&
            RollingGrowthScanBatchReady(847413, 3944402, 4, 8, 8) &&
            !RollingGrowthScanBatchReady(20000, 3944402, 4, 2, 8) &&
            RollingGrowthScanBatchReady(250, 1000, 4, 2, 8),
            "batch fraction or full-feeder headroom rule changed");
    Require(!RollingGrowthScanBatchReady(0, 1000, 4, 8, 8) &&
            !RollingGrowthScanBatchReady(1, 0, 4, 8, 8) &&
            !RollingGrowthScanBatchReady(1, 1000, 4, 9, 8) &&
            !RollingGrowthScanBatchReady(1, 1000, 1, 8, 8) &&
            !RollingGrowthScanBatchReady(1000, 1000, 4, 0, 8),
            "invalid/full feeder facts admitted growth");
    Require(RollingGrowthScanBatchReady(250, 1000, 4, 1, 8) &&
            !RollingGrowthScanBatchReady(249, 1000, 4, 1, 8),
            "singleton growth ignored its byte batch or was rejected by source count");
    std::vector<axiom::ScanFoldLevel> levels(4);
    levels[1] = {200, 100, 2, true, false};
    levels[1].rolling_growth = true;
    levels[2] = {800, 200, 4, true, true};
    levels[2].promotion_blocked = true;
    levels[3] = {10000, 5000, 2, true, false};
    const auto plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 1 && plans[0].source_tier == 1 && plans[0].grow_resident &&
            plans[0].target.work_pages == 800 && plans[0].target.removed_runs == 2,
            "rolling planner omitted resident work or admitted downstream cascade");
    levels[1].rolling_growth = false;
    levels[1].promotion_blocked = true;
    Require(axiom::PlanScanFolds(levels, 2, false).empty(), "tiny optional input bypassed growth");
    levels[1] = {847413, 100000, 8, true, false};
    levels[1].rolling_growth = RollingGrowthScanBatchReady(847413, 3944402, 4, 8, 8);
    levels[2].youngest_pages = 3944402;
    const auto full = axiom::PlanScanFolds(levels, 2, false);
    Require(full.size() == 1 && full[0].grow_resident && full[0].target.removed_runs == 8 &&
            full[0].target.work_pages == 2 * (847413ull + 3944402ull),
            "full feeder escaped total resident cost or bottom mass protection");
    Fixture scans, points;
    scans.Step(27000, 162000, 18, 400000); scans.Step(27000, 162000, 18, 400000);
    points.Step(0, 1000000); points.Step(0, 1000000);
    Require(BestTier(scans.policy, full) == 1 && BestTier(points.policy, full) == SIZE_MAX,
            "full feeder did not follow current foreground scan/point pressure");
    // Grow a tiny young run one tier higher while the expensive lower batch
    // accumulates. Full resident cost is still ranked against all other work.
    std::vector<axiom::ScanFoldLevel> upper(5);
    upper[1] = {4000, 2000, 2, true, true};
    upper[1].rolling_growth = RollingGrowthScanBatchReady(4000, 10000, 8, 2, 8);
    upper[2] = {20000, 10000, 2, true, true};
    upper[2].promotion_blocked = true;
    upper[3] = {8000000, 3944402, 3, true, false};
    upper[3].promotion_blocked = true;
    upper[4] = {100000000, 50000000, 2, true, false};
    const auto partial = axiom::PlanScanFolds(upper, 2, false);
    Require(partial.size() == 1 && partial[0].source_tier == 1 && partial[0].grow_resident &&
                partial[0].target.work_pages == 28000 && partial[0].target.removed_runs == 2 &&
                BestTier(scans.policy, partial) == 1 && BestTier(points.policy, partial) == SIZE_MAX,
            "cheap upper growth missing, mispriced, or allowed under point-only pressure");
    const Target choices[] = {partial[0].target, {4000, 2}};
    Require(scans.policy.Select(choices, 2) == 1,
            "resident fold preempted a cheaper coalescing target");
}

void RollingBottomSiblingGrowth() {
    using axiom::ShouldGrowRollingBottomSibling;
    // Actual v19 payload pages: 163.624 GB older run and 9.557 GB younger run.
    constexpr uint64_t older = 39947217, young = 2333254;
    Require(ShouldGrowRollingBottomSibling(older, young, 2, 2),
            "small bottom arrival still forces a full-bottom rewrite");
    Require(!ShouldGrowRollingBottomSibling(older, older, 2, 2) &&
            !ShouldGrowRollingBottomSibling(1001, 501, 2, 2) &&
            ShouldGrowRollingBottomSibling(1001, 500, 2, 2),
            "bottom size band prevents balanced full-bottom progress");
    Require(ShouldGrowRollingBottomSibling(UINT64_MAX, UINT64_MAX / 2, 2, 2) &&
            !ShouldGrowRollingBottomSibling(UINT64_MAX, UINT64_MAX / 2 + 1, 2, 2),
            "bottom reference comparison overflows");
    Require(!ShouldGrowRollingBottomSibling(older, young, 1, 2) &&
            !ShouldGrowRollingBottomSibling(older, young, 3, 2) &&
            !ShouldGrowRollingBottomSibling(0, young, 2, 2) &&
            !ShouldGrowRollingBottomSibling(older, 0, 2, 2) &&
            !ShouldGrowRollingBottomSibling(older, young, 1, 1),
            "invalid or non-full bottom gained a replacement claim");
    std::vector<axiom::ScanFoldLevel> levels(4);
    levels[2] = {1200000, 600000, 2, true, false};
    levels[2].fanout = 4;
    levels[3] = {older + young, young, 2, true, false};
    levels[3].fanout = 2;
    levels[2].rolling_growth = ShouldGrowRollingBottomSibling(older, young, 2, 2) &&
        axiom::RollingGrowthScanBatchReady(levels[2].pages, young, 2, 2, 4);
    const auto plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 1 && plans[0].source_tier == 2 && plans[0].grow_resident &&
            plans[0].target.work_pages == 2 * (1200000 + young) &&
            plans[0].target.incoming_pages == 1200000 && plans[0].target.removed_runs == 2,
            "bottom growth omitted young-run work or charged the untouched large sibling");
    levels[2].rolling_growth = false;
    Require(axiom::PlanScanFolds(levels, 2, false).empty(),
            "full bottom admitted promotion without a legal replacement");
    levels[2].rolling_growth = true;
    levels[2].promotion_blocked = true;
    Require(axiom::PlanScanFolds(levels, 2, false).empty(),
            "unready incoming batch bypassed bottom growth sizing");
}

void SingletonResidentInputs() {
    using axiom::ScanFoldHasEnoughInputs;
    Require(ScanFoldHasEnoughInputs(1, true, 2) &&
            !ScanFoldHasEnoughInputs(1, false, 2) &&
            !ScanFoldHasEnoughInputs(0, true, 0) &&
            !ScanFoldHasEnoughInputs(1, true, 3) &&
            ScanFoldHasEnoughInputs(2, true, 3),
            "actual input minimum disagrees with fan-in relief");
    std::vector<axiom::ScanFoldLevel> levels(5);
    levels[1] = {250, 250, 1, true, true};
    levels[1].rolling_growth = true;
    levels[2] = {1000, 1000, 1, true, true};
    levels[3] = {10000, 10000, 1, true, true};
    levels[4] = {100000, 100000, 1, true, false};
    const auto plans = axiom::PlanScanFolds(levels, 2, false);
    Require(plans.size() == 1 && plans[0].source_tier == 1 && plans[0].grow_resident &&
            plans[0].target.work_pages == 2500 && plans[0].target.removed_runs == 1,
            "singleton resident growth omitted cost or relief");
    Require(axiom::PlanScanFolds(levels, 3, false).empty(), "larger input minimum bypassed");
    levels[1].rolling_growth = false;
    Require(axiom::PlanScanFolds(levels, 0, false).empty(), "one-run promotion claimed relief");
}

void GroupedDiskTiers() {
    using axiom::RollingGroupedGrowthAmortized;
    Require(!RollingGroupedGrowthAmortized(124,1000,4,2) &&
            RollingGroupedGrowthAmortized(125,1000,4,2) &&
            !RollingGroupedGrowthAmortized(125,1000,4,1) &&
            !RollingGroupedGrowthAmortized(0,1000,4,2) &&
            !RollingGroupedGrowthAmortized(1000,0,4,2) &&
            !RollingGroupedGrowthAmortized(1000,1000,1,2), "grouped batch bound");
    Require(!RollingGroupedGrowthAmortized(UINT64_MAX/8,UINT64_MAX,4,2) &&
            RollingGroupedGrowthAmortized(UINT64_MAX/8+1,UINT64_MAX,4,2) &&
            RollingGroupedGrowthAmortized(2,UINT64_MAX,UINT32_MAX,UINT32_MAX),
            "grouped fraction overflow or rounding");
    std::vector<axiom::ScanFoldLevel> levels(6);
    for (auto& level : levels) { level.complete=true; level.fanout=8; }
    levels[0].pages=10000; levels[0].runs=7; // Never buy allowance from L0.
    levels[1].pages=25; levels[1].runs=1;
    // Tier2 empty, but still a fully owned intervening tier.
    levels[3].pages=100; levels[3].runs=1; levels[3].grouped_resident_legal=true;
    levels[4].pages=1800; levels[4].youngest_pages=1000; levels[4].runs=2; levels[4].fanout=4;
    levels[5].pages=100000; levels[5].runs=2;
    auto plans=axiom::PlanGroupedScanFolds(levels,2);
    Require(plans.size()==1 && plans[0].first_source_tier==1 && plans[0].source_tier==3 &&
            plans[0].grow_resident && plans[0].target.work_pages==2250 &&
            plans[0].target.removed_runs==2, "grouped plan price or topology");
    Fixture scans, points;
    scans.Step(); scans.Step(); points.Step(0,1000000); points.Step(0,1000000);
    Require(scans.policy.CanStart(plans[0].target) && !points.policy.CanStart(plans[0].target),
            "grouping bypassed foreground traffic pressure");
    levels[1].pages=24;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "empty tier bought growth allowance");
    levels[1].pages=25; levels[4].youngest_pages=1125;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "same small batch could immediately rewrite larger resident");
    levels[4].youngest_pages=1000; levels[2].complete=false;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "group skipped incomplete intervening tier");
    levels[2].complete=true; levels[2].pages=1;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "empty run set with nonzero pages accepted");
    levels[2].pages=0; levels[2].runs=1;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "missing source payload accepted");
    levels[2].pages=1;
    plans=axiom::PlanGroupedScanFolds(levels,2);
    Require(plans.size()==1 && plans[0].target.removed_runs==3 && plans[0].target.work_pages==2252,
            "third populated source tier not counted exactly once");
    levels[4].runs=4;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "group expanded a full destination capacity");
    levels[4].runs=2; levels[3].grouped_resident_legal=false;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "unsafe resident selected");
    levels[3].grouped_resident_legal=true; levels[4].youngest_pages=UINT64_MAX;
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "group work overflow became cheap");
    levels[4].youngest_pages=1000; levels.pop_back();
    Require(axiom::PlanGroupedScanFolds(levels,2).empty(), "group selected a bottom rewrite");
}

void GroupedPromotionWithoutResident() {
    std::vector<axiom::ScanFoldLevel> levels(6);
    for (auto& level : levels) { level.complete = true; level.fanout = 8; }
    levels[0].pages = 100000; levels[0].runs = 7; // L0 never buys relief.
    levels[1].pages = 25; levels[1].runs = 1;
    levels[3].pages = 100; levels[3].runs = 2;
    levels[3].grouped_source_legal = true; levels[3].output_has_room = true;
    levels[4].fanout = 4; // Empty ordinary output; no resident is required.
    levels[5].pages = 10000; levels[5].runs = 1;
    auto plans = axiom::PlanGroupedScanFolds(levels, 3);
    Require(plans.size() == 1 && plans[0].first_source_tier == 1 &&
            plans[0].source_tier == 3 && !plans[0].grow_resident &&
            plans[0].target.work_pages == 250 && plans[0].target.removed_runs == 2 &&
            plans[0].target.incoming_pages == 0 && !plans[0].target.requires_pressure_funding,
            "ordinary grouped promotion omitted source cost or required a resident");
    Fixture scans, points;
    scans.Step(); scans.Step(); points.Step(0,1000000); points.Step(0,1000000);
    Require(scans.policy.CanStart(plans[0].target) && !points.policy.CanStart(plans[0].target),
            "ordinary grouping bypassed current scan pressure");
    Require(axiom::PlanGroupedScanFolds(levels, 4).empty(), "ordinary group bypassed input minimum");
    levels[1].pages = 0; levels[1].runs = 0;
    Require(axiom::PlanGroupedScanFolds(levels, 2).empty(), "empty tiers manufactured a group");
    levels[1].pages = 25; levels[1].runs = 1;
    levels[2].complete = false;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group crossed incomplete hole");
    levels[2].complete = true; levels[2].pages = 1;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group accepted pages without a run");
    levels[2].pages = 0; levels[2].runs = 1;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group accepted run without payload");
    levels[2].runs = 0;
    levels[3].promotion_blocked = true;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group bypassed promotion mass guard");
    levels[3].promotion_blocked = false; levels[3].output_has_room = false;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group invented destination capacity");
    levels[3].output_has_room = true; levels[4].runs = 4;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group overfilled destination window");
    levels[4].runs = 0; levels[4].complete = false;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group accepted incomplete destination");
    levels[4].complete = true; levels[3].grouped_source_legal = false;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group bypassed execution capability");
    levels[3].grouped_source_legal = true; levels[1].pages = UINT64_MAX;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group page sum overflow became cheap");
    levels[1].pages = UINT64_MAX / 2;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group read/write price overflowed");
    levels[1].pages = 25; levels[1].runs = UINT32_MAX;
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group run count overflowed");
    levels[1].runs = 1;
    // Both choices must be priced independently when a resident exists.
    levels[3].grouped_resident_legal = true;
    levels[4].runs = 1; levels[4].pages = levels[4].youngest_pages = 1000;
    plans = axiom::PlanGroupedScanFolds(levels, 3);
    Require(plans.size() == 2 && !plans[0].grow_resident && plans[1].grow_resident &&
            plans[0].target.work_pages == 250 && plans[1].target.work_pages == 2250 &&
            plans[0].target.removed_runs == 2 && plans[1].target.removed_runs == 3 &&
            scans.policy.Prefer(plans[0].target, plans[1].target),
            "ordinary group was coupled to expensive resident replacement");
    levels.pop_back();
    Require(axiom::PlanGroupedScanFolds(levels, 3).empty(), "group included the bottom output");
}

void PressureCanCoalesceBeyondGeometricBatch() {
    std::vector<axiom::ScanFoldLevel> levels(5);
    for (auto& level : levels) { level.complete = true; level.fanout = 8; }
    levels[1].pages = 1; levels[1].runs = 1;
    levels[2].pages = 1; levels[2].runs = 1;
    levels[2].grouped_resident_legal = true;
    levels[2].promotion_blocked = true; // Existing byte batch is too small.
    levels[3].pages = 2000; levels[3].youngest_pages = 1000;
    levels[3].runs = 2; levels[3].fanout = 4;
    levels[4].pages = 100000; levels[4].runs = 2;
    Fixture scans;
    for (int i = 0; i < 4; ++i) scans.Step(10000, 0, 6);
    Require(axiom::PlanScanFolds(levels, 2, false).empty() &&
                axiom::PlanGroupedScanFolds(levels, 2).empty(), "fixture already geometrically ready");
    const auto single = axiom::PlanScanFolds(levels, 2, false, &scans.policy);
    const auto grouped = axiom::PlanGroupedScanFolds(levels, 2, &scans.policy);
    Require(single.size() == 1 && single[0].grow_resident &&
                single[0].target.work_pages == 2002 && single[0].target.incoming_pages == 1 &&
                single[0].target.requires_pressure_funding, "scan-funded singleton growth missing or mispriced");
    Require(grouped.size() == 1 && grouped[0].first_source_tier == 1 &&
                grouped[0].target.work_pages == 2004 && grouped[0].target.incoming_pages == 2 &&
                grouped[0].target.requires_pressure_funding, "scan-funded grouped growth missing or mispriced");
    scans.sample.writes += 10000; scans.sample.write_bytes += 1000000;
    scans.Step(10000, 0, 6);
    Require(axiom::PlanScanFolds(levels, 2, false, &scans.policy).empty() &&
                axiom::PlanGroupedScanFolds(levels, 2, &scans.policy).empty(),
            "write pressure failed to remove the same expensive topology choices");
    levels[3].grouped_resident_legal = true;
    levels[3].promotion_blocked = true;
    for (int i = 0; i < 12; ++i) scans.Step(10000, 0, 6);
    for (const auto& plan : axiom::PlanScanFolds(levels, 2, false, &scans.policy))
        Require(plan.source_tier != 3, "scan funding bypassed independent bottom mass protection");
}
void SubstantialSiblingsWithoutBottomPromotion() {
    Fixture scan, points;
    for (int i=0;i<4;++i) { scan.Step(10000,0,6); points.Step(0,100000); }
    std::vector<axiom::ScanFoldLevel> levels(5);
    levels[3] = {13500,7000,2,true,false,false};
    levels[3].fanout=4; levels[3].largest_pages=7000;
    levels[3].sibling_coalescence_legal=true; levels[3].promotion_blocked=true;
    levels[4] = {36500,22600,2,true,false,false}; levels[4].fanout=2;
    auto plans=axiom::PlanSiblingScanFolds(levels,2);
    Require(plans.size()==1 && plans[0].same_tier && plans[0].source_tier==3 &&
        !plans[0].grow_resident && plans[0].first_source_tier==UINT32_MAX &&
        plans[0].target.work_pages==27000 && plans[0].target.removed_runs==1 &&
        plans[0].target.incoming_pages==6500 && plans[0].target.requires_pressure_funding,
        "substantial siblings not priced within their own tier");
    Require(scan.policy.CanStart(plans[0].target) && !points.policy.CanStart(plans[0].target),
        "sibling choice bypassed foreground pressure");
    scan.sample.writes+=10000000; scan.sample.write_bytes+=1000000000;
    scan.Step(10000,0,6);
    Require(!scan.policy.CanStart(plans[0].target), "sibling rewrite ignored competing writes");
    levels[3].runs=4;
    Require(axiom::PlanSiblingScanFolds(levels,2).empty(), "sibling job invented an extra slot");
    levels[3].runs=2; levels[3].largest_pages=13499;
    Require(axiom::PlanSiblingScanFolds(levels,2).empty(), "tiny sibling triggered resident reprocessing");
    levels[3].largest_pages=7000; levels[3].complete=false;
    Require(axiom::PlanSiblingScanFolds(levels,2).empty(), "partial cohort coalesced");
    levels[3].complete=true; levels[3].sibling_coalescence_legal=false;
    Require(axiom::PlanSiblingScanFolds(levels,2).empty(), "unowned sibling path admitted");
    levels[4].sibling_coalescence_legal=true; levels[4].largest_pages=22600; levels[4].fanout=4;
    Require(axiom::PlanSiblingScanFolds(levels,2).empty(), "same-tier scan choice included bottom");
}
} // namespace

int main() {
    RollingRelativeSizing();
    RollingBottomSiblingGrowth();
    SingletonResidentInputs();
    GroupedDiskTiers();
    GroupedPromotionWithoutResident();
    PressureCanCoalesceBeyondGeometricBatch();
    SubstantialSiblingsWithoutBottomPromotion();
    NoUnproductiveWork();
    PendingScansRemainDemandWhileGetsStillCompete();
    HysteresisWithoutCreditsOrDemandAge();
    HeadroomAndCounterReset();
    FullScalePressureAndNoSizeCeiling();
    ForegroundTrafficNotWaitTime();
    WritePressureFundsResidentCost();
    GeometricBatchesMustPayRecurringWork();
    SelectableModesPreserveTheirEquations();
    MixedTrafficAndNecessaryScanPayload();
    WholeTopologyAndResidentCost();
    L0CompetesAndInvalidTopology();
    BottomSourceBalanceCannotBorrowGiantMass();
    BottomCompetesWithFullCost();
    RollingBottomDoesNotRewriteResidents();
    RollingOversizedOptionalPricesResident();
    std::cout << "whole-topology selection preserves pressure, total rewrite cost, "
                 "destination capacity, headroom and counter epochs without credits/timers\n";
}
