#!/usr/bin/env python3
"""Read existing TX log job intervals and compare work through phase boundaries."""
import argparse
import collections
import importlib.util
import json
from pathlib import Path
import re
import sys
sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
spec = importlib.util.spec_from_file_location('merge_log', HERE.parent/'kernel/watch_deep_merge.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def read_packet(packet):
    events = []
    if (packet/'diagnostic.jsonl').exists():
        for line in (packet/'diagnostic.jsonl').open():
            try:
                events.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    begin = next((r for r in events if r.get('event') == 'mixed-begin'), None)
    if begin is None:
        return {'packet': str(packet), 'state': 'NO_MIXED_BEGIN'}
    log = module.MergeLog()
    latest_ns = 0
    with (packet/'stderr.log').open(errors='replace') as stream:
        for line in stream:
            # Keep original line numbers, but avoid all regex work for other log families.
            if not any(s in line for s in ('rolling-bottom-deepen', 'alloc-out',
                'destination-fold-memory', 'cooperative-plan', 'streaming-route-plan',
                'route-flip sweep:', 'free-inputs', '[axiom-phase]', ' phases:')):
                log.line += 1
                continue
            stamp = re.search(r'end_mono_us=(\d+)', line)
            if stamp:
                latest_ns = max(latest_ns, int(stamp[1])*1000)
            phase = re.search(r'elapsed_us=(\d+) phase=(\S+) subject=(bucket-\d+)(?:\s|$)', line)
            if phase and phase[3] in log.active:
                log.active[phase[3]].setdefault('phases', {})[phase[2]] = {
                    'seconds': int(phase[1])/1e6, 'end_ns': int(stamp[1])*1000 if stamp else None}
            freed = re.search(r'free-inputs ((?:bucket-\d+\s+)+)\(out=(bucket-\d+)\)', line)
            if freed and freed[2] in log.active:
                source_ids = re.findall(r'bucket-\d+', freed[1])
                log.active[freed[2]]['source_runs_at_retirement'] = [
                    dict(log.live_runs[x], tier=log.tier(x)) if x in log.live_runs else
                    {'out': x, 'tier': log.tier(x), 'output_records': None, 'prior_merge_unknown': True}
                    for x in source_ids]
            log.ingest(line.rstrip('\n'))
    complete = [j for j in log.completed.values() if 'completion' in j]
    for j in complete:
        total = re.search(r' total=([\d.]+)', j['completion'])
        j['total_seconds'] = float(total[1]) if total else None
        j['retired_ns'] = j.get('phases', {}).get('merge-retire-delete', {}).get('end_ns')
        sources = j.get('source_runs_at_retirement', [])
        j['input_record_count'] = sum(s['output_records'] for s in sources) if sources and all(s.get('output_records') is not None for s in sources) else None
    end = min(latest_ns, begin['measurement_end_monotonic_ns'])
    boundaries = [('pre_mixed', 0, begin['begin_monotonic_ns']),
                  ('warmup', begin['begin_monotonic_ns'], min(end, begin['warmup_end_monotonic_ns']))]
    if end > begin['warmup_end_monotonic_ns']:
        boundaries.append(('measurement_so_far', begin['warmup_end_monotonic_ns'], end))
    phases = {}
    for name, low, high in boundaries:
        if high <= low:
            continue
        jobs = [j for j in complete if j['retired_ns'] and low < j['retired_ns'] <= high]
        by_level = collections.defaultdict(lambda: dict(jobs=0, input_bytes=0, known_output_records=0,
                                                        missing_output_record_jobs=0, summed_job_seconds=0.0,
                                                        missing_elapsed_jobs=0))
        for j in jobs:
            row = by_level[str(j['destination_tier'])]
            row['jobs'] += 1
            row['input_bytes'] += j['input_bytes']
            row['known_output_records'] += j.get('output_records') or 0
            row['missing_output_record_jobs'] += int(j.get('output_records') is None)
            row['summed_job_seconds'] += j['total_seconds'] or 0
            row['missing_elapsed_jobs'] += int(j['total_seconds'] is None)
        live = {}
        for j in sorted((j for j in complete if j['retired_ns'] and j['retired_ns'] <= high), key=lambda x: (x['retired_ns'], x['completion_line'])):
            for source in j.get('confirmed_input_ids', []):
                live.pop(source, None)
            live[j['out']] = {'out': j['out'], 'destination_tier': j['destination_tier'],
                              'output_records': j.get('output_records'), 'retired_ns': j['retired_ns']}
        large = []
        for j in jobs:
            if j['input_bytes'] < 10*(1<<30):
                continue
            large.append({k: j.get(k) for k in ('out', 'plan_line', 'completion_line', 'destination_tier',
                'input_bytes', 'input_record_count', 'output_records', 'confirmed_input_ids',
                'producer_begin_ns', 'producer_complete_ns', 'retired_ns', 'total_seconds')})
            large[-1]['producer_begin_relative_mixed_seconds'] = (j['producer_begin_ns']-begin['begin_monotonic_ns'])/1e9 if j.get('producer_begin_ns') else None
            large[-1]['retired_relative_mixed_seconds'] = (j['retired_ns']-begin['begin_monotonic_ns'])/1e9
            large[-1]['crossed_phase_begin'] = j.get('producer_begin_ns', high) < low
            large[-1]['source_runs'] = j.get('source_runs_at_retirement')
        crossing = [dict(out=j['out'], plan_line=j['plan_line'], destination_tier=j['destination_tier'],
                         input_bytes=j['input_bytes'], producer_begin_ns=j.get('producer_begin_ns'),
                         known_retired_ns=j.get('retired_ns')) for j in [*complete, *log.active.values()]
                    if j.get('producer_begin_ns', high+1) <= high and (j.get('retired_ns') or latest_ns+1) > high]
        phases[name] = dict(begin_ns=low, end_ns=high, by_destination_tier=dict(by_level),
                            large_completed_jobs=large, jobs_crossing_end=crossing,
                            reconstructed_disk_runs_excluding_L0=list(live.values()),
                            reconstructed_run_counts_excluding_L0=dict(collections.Counter(str(j['destination_tier']) for j in live.values())))
    return dict(packet=str(packet), latest_phase_marker_ns=latest_ns, mixed_begin=begin,
                completed_jobs=len(complete), completed_missing_retirement_timestamp=sum(j['retired_ns'] is None for j in complete),
                active_jobs=len(log.active), bottom_births=log.births, phases=phases,
                large_job_threshold_bytes=10*(1<<30))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', default='merge-boundary-comparison.json')
    args = parser.parse_args()
    target = (HERE/args.output).resolve()
    if target.parent != HERE:
        parser.error('output must remain inside analyzer directory')
    candidate = read_packet(HERE.parent/'followups/tx')
    baseline = read_packet(ROOT/'relational-durable-v23')
    result = dict(candidate=candidate, baseline=baseline, caveats=[
        'Only existing stderr and diagnostic streams are read. No profiling, mutation or benchmark is launched.',
        'Completed jobs are assigned by retirement time, not start time. Boundary-crossing jobs are explicit. Their entire input bytes are counted once at completion, not allocated by elapsed duration.',
        'input-work-bytes are logical planned merge input page bytes, not measured physical read+write bytes. Record counts are native output counts, or a sum of known source output counts; missing source counts remain null.',
        'Reconstructed topology excludes L0 and depends on complete retirement/free-input lines. Interleaved/missing log fields can leave stale membership; this is not an exact atomic native topology snapshot.',
        'Per-job elapsed sums overlap and are not additive critical-path time. A changed warmup merge schedule is not proof of a persistent measured transaction regression.',
        'Large means input >=10GiB solely for concise reporting; all completed jobs are included in per-level sums.'
    ])
    target.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({'output': str(target), 'candidate_completed': candidate.get('completed_jobs'),
                      'candidate_missing_end': candidate.get('completed_missing_retirement_timestamp'),
                      'baseline_completed': baseline.get('completed_jobs'),
                      'baseline_missing_end': baseline.get('completed_missing_retirement_timestamp')}, indent=2))


if __name__ == '__main__':
    main()
