#include "scan_fold_planner.h"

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
    Fixture() {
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

void BottomCompetesWithFullCost() {
    Fixture f, points;
    f.Step(1000, 0, 8); f.Step(1000, 0, 8);
    points.Step(0, 1000000); points.Step(0, 1000000);
    std::vector<axiom::ScanFoldLevel> levels(5);
    levels[1] = {2000, 1000, 2, true, true, false};
    levels[2] = {4000, 1000, 4, true, true, false};
    levels[3] = {6000, 2500, 2, true, false, false, true};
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
    Require(!axiom::ScanBottomFoldAmortized(0, 1) &&
                !axiom::ScanBottomFoldAmortized(1, 0) &&
                !axiom::ScanBottomFoldAmortized(UINT64_MAX, UINT64_MAX / 2) &&
                axiom::ScanBottomFoldAmortized(UINT64_MAX, UINT64_MAX / 2 + 1),
            "bottom mass bound overflowed or rounded down");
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
} // namespace

int main() {
    NoUnproductiveWork();
    HysteresisWithoutCreditsOrDemandAge();
    HeadroomAndCounterReset();
    FullScalePressureAndNoSizeCeiling();
    ForegroundTrafficNotWaitTime();
    MixedTrafficAndNecessaryScanPayload();
    WholeTopologyAndResidentCost();
    L0CompetesAndInvalidTopology();
    BottomCompetesWithFullCost();
    RollingBottomDoesNotRewriteResidents();
    std::cout << "whole-topology selection preserves pressure, total rewrite cost, "
                 "destination capacity, headroom and counter epochs without credits/timers\n";
}
