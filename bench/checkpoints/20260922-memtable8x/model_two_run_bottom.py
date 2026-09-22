#!/usr/bin/env python3
"""Read-only, unique-key LOAD volume model, NOT an engine or timing simulator.

Replay observed flush sizes through ...8,4,2 and uniform K=8. The graded case
deepens by merging the full bottom, then widens emptied tiers. Compare
pressure/full triggers and ideal fused carries.
No duplicates, scans, concurrency, physical page rounding or metadata are modeled.
Unflushed load residue is split into median-sized runs. No final full-tree drain.
"""
import argparse
import json
import pathlib
import re
import statistics


def replay(leaves, eager, fuse, uniform=False):
    levels, caps = [[], [], []], [8, 8, 8] if uniform else [8, 4, 2]
    written, jobs = 0, 0

    def regrade():
        if uniform:
            return
        for tier, runs in enumerate(levels):
            if not runs:
                caps[tier] = 8 if tier == 0 else min(8, 2 ** (len(levels) - tier))

    def spill(tier):
        nonlocal jobs
        if tier == len(levels) - 1:
            levels.append([])
            caps.append(8 if uniform else 2)
        count = sum(levels[tier])
        levels[tier] = []
        jobs += 1
        regrade()
        add(tier + 1, count, False)
        regrade()

    def add(tier, count, leaf):
        nonlocal written
        if len(levels[tier]) >= caps[tier]:
            spill(tier)
        # All memtable outputs are materialized. Ideal carry only avoids an
        # intermediate on-disk output that would immediately be merged again.
        if eager and fuse and not leaf and len(levels[tier]) + 1 == caps[tier]:
            levels[tier].append(count)
            spill(tier)
        else:
            written += count
            levels[tier].append(count)
            if eager and len(levels[tier]) == caps[tier]:
                spill(tier)

    inserted = 0
    for count in leaves:
        assert count > 0
        add(0, count, True)
        inserted += count
        assert sum(map(sum, levels)) == inserted
        assert all(len(runs) <= cap for runs, cap in zip(levels, caps))
        assert caps[-1] == (8 if uniform else 2)
    return dict(trigger='full' if eager else 'pressure', ideal_fused_carry=fuse,
                geometry='uniform-k8' if uniform else 'graded-bottom-k2',
                inserted_records=inserted, written_record_equivalents=written,
                logical_record_write_amplification=written / inserted,
                merge_jobs=jobs, final_K=caps,
                final_level_records=list(map(sum, levels)))


def analyze(root):
    leaves = []
    with (root / 'run.log').open() as stream:
        for line in stream:
            if line.startswith('Run threads:'):
                break
            match = re.search(r'\[axiom-flush-ranges\].*? records=(\d+) ', line)
            if match:
                leaves.append(int(match[1]))
    observed = sum(leaves)
    assert leaves and 0 < observed <= 5_000_000_000
    residue = 5_000_000_000 - observed
    typical = int(statistics.median(leaves))
    while residue:
        count = min(residue, typical)
        leaves.append(count)
        residue -= count
    return dict(root=str(root), model='unique-load-only-not-a-performance-result',
                observed_flushed_records=observed,
                synthesized_residue_records=5_000_000_000 - observed,
                leaf_runs=len(leaves), scenarios=[replay(leaves, *mode, uniform=uniform)
                    for uniform in (False, True)
                    for mode in ((False, False), (True, False), (True, True))])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('roots', nargs='*', type=pathlib.Path)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        assert replay([1] * 8, True, False)['written_record_equivalents'] == 16
        assert replay([1] * 32, True, False)['written_record_equivalents'] == 96
        assert replay([1] * 32, True, True)['written_record_equivalents'] == 88
        assert replay([1] * 64, True, False)['written_record_equivalents'] == 256
        assert replay([1] * 64, True, True)['written_record_equivalents'] == 208
        assert replay([1] * 8, True, False, True)['written_record_equivalents'] == 16
        assert replay([1] * 64, True, False, True)['written_record_equivalents'] == 192
        assert replay([1] * 64, True, True, True)['written_record_equivalents'] == 184
        assert replay([1] * 64, False, False, True)['written_record_equivalents'] == 120
        for mode in ((False, False), (True, False), (True, True)):
            replay([3, 17, 1, 5] * 1000, *mode)
            replay([3, 17, 1, 5] * 1000, *mode, uniform=True)
        print('PASS: arithmetic, conservation, graded/uniform caps and heterogeneous cohorts')
    else:
        assert args.roots, 'at least one run root required'
        print(json.dumps([analyze(root) for root in args.roots], indent=2))
