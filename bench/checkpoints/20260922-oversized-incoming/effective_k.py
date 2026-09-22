#!/usr/bin/env python3
"""Reconstruct live non-L0 run K from archived populations and width telemetry.

Level width extrema include empty IDs. Do not label those as live-run debt.
Use live populations plus the runtime's per-value weighted fcN/kN diagnostic
to constrain integer per-run K. Report ambiguity rather than choose an answer.
No database access or new instrumentation is involved.
"""
import argparse
import itertools
import json
import math
import pathlib
import re


def assignments(populations, low, high, fc, effective):
    if not 0 < low <= high <= 64:
        raise ValueError('invalid width bounds')
    if (high - low + 1) ** len(populations) > 100000:
        raise ValueError('ambiguous width space too large for bounded enumeration')
    found = []
    for widths in itertools.product(range(low, high + 1), repeat=len(populations)):
        predicted = sum(n / 2**k for n, k in zip(populations, widths))
        predicted_k = math.log2(sum(populations) / predicted)
        # Native diagnostics round fcN to three decimals and kN to one.
        if abs(predicted - fc) <= .000500001 and abs(predicted_k - effective) <= .050000001:
            found.append(widths)
    return found


def analyze(root, geometry):
    if pathlib.Path(geometry['root']).resolve() != root.resolve():
        raise ValueError('wrong geometry root')
    log = (root / 'run.log').read_text()
    drains = re.findall(r'^\[axiom-trl-drain\] (.*)$', log, re.M)
    if len(drains) != 1:
        raise ValueError('requires one final quiescent routing diagnostic')
    drain = drains[0]
    global_k = int(re.search(r'\bK_GLOBAL=(\d+)', drain)[1])
    diagnostic = {}
    for match in re.finditer(r'(?:^| )L(\d+) (.*?)(?= L\d+ | \| |$)', drain):
        fields = dict(re.findall(r'(\w+)=([\d.]+)', match[2]))
        diagnostic[int(match[1])] = fields
    levels = []
    for tier in geometry['final_non_l0']:
        live = tier['runs']
        route = tier['routing']
        observed = diagnostic[route['level']]
        populations = [run['records'] for run in live]
        if sum(populations) != route['entries'] or int(observed['nv']) != route['entries']:
            raise ValueError('live run populations and routing counters disagree')
        if not live:
            continue
        candidates = assignments(populations, route['known_k_min'], route['known_k_max'],
                                 float(observed['fcN']), float(observed['kN']))
        if not candidates:
            raise ValueError('no integer run widths explain the archived telemetry')
        runs = []
        for index, run in enumerate(live):
            possible = sorted({widths[index] for widths in candidates})
            runs.append(dict(id=run['id'], records=run['records'],
                effective_k=possible[0] if len(possible) == 1 else None,
                possible_k=possible,
                lag_bits=max(0, global_k-possible[0]) if len(possible) == 1 else None))
        levels.append(dict(tier=tier['tier'], routing_level=route['level'],
            current_global_k=global_k, field_contract_k=route['contract_k'],
            registry_k_min_including_empty_ids=route['known_k_min'],
            registry_k_max_including_empty_ids=route['known_k_max'],
            live_weighted_k=float(observed['kN']), live_predicted_candidates=float(observed['fcN']),
            consistent_assignments=len(candidates), runs=runs))
    return dict(root=str(root), global_k=global_k, non_l0_levels=levels,
        caveats=[
            'Effective K is reconstructed, not a new direct per-value dump.',
            'Uniform registry widths are exact for all values. Mixed widths are constrained by live run populations and the runtime per-value weighted diagnostic.',
            'Empty IDs have no population and cannot create live-run debt in this report.',
            'Any ambiguity is retained as possible_k; only unique assignments receive effective_k.',
            'fcN is a width-based expectation, not the independently measured negative-query FPR.',
            'This report covers non-L0 disk runs; final L0 width bounds remain in the native telemetry.'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('geometry', type=pathlib.Path)
    parser.add_argument('--output', type=pathlib.Path)
    args = parser.parse_args()
    geometry = json.loads(args.geometry.read_text())
    if isinstance(geometry, list):
        matches = [r for r in geometry if pathlib.Path(r['root']).resolve() == args.root.resolve()]
        if len(matches) != 1:
            raise ValueError('geometry must contain exactly one matching root')
        geometry = matches[0]
    encoded = json.dumps(analyze(args.root, geometry), indent=2, allow_nan=False) + '\n'
    if args.output:
        with args.output.open('x') as stream:
            stream.write(encoded)
    else:
        print(encoded, end='')


if __name__ == '__main__':
    main()
