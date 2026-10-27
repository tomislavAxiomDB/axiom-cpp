#!/usr/bin/env python3
"""Account for the observed load regression using saved logs only."""
import datetime
import json
import re
from pathlib import Path

R = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-pressure-service')
DEST = (R, Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
        W/'bench/checkpoints/20261020-pressure-service')
D = json.loads((R/'size-distance-v23-merge-lineage.json').read_text())
result = {
    'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
    'question': 'Where and why did the size-distance change increase loading merge work?',
    'scope': 'Read-only analysis of existing matched pre-change A and both candidate A logs; no engine, configuration, or run changes.',
    'conclusion': 'Additional early resident rewrites start at about 18 seconds. The dominant loading change follows the removal of later L3 growth: four smaller L3 runs fill their slots sooner, demanding the L4-to-L5 promotion at about 4.08B inserted records rather than 4.96B. That promotion and the following L3-to-L4 merge finish during loading instead of extending into or executing during A.',
    'source': {
        'free_slot_size_rule': str(W/'src/database.cpp')+':1919',
        'size_predicate': str(W/'include/rolling_fold_policy.h')+':12',
        'required_promotion': str(W/'src/database.cpp')+':1960',
        'exact_carry_and_growth_selection': str(W/'src/database.cpp')+':7203',
        'new_bottom': str(W/'src/rolling_tiers.cpp')+':228',
    },
    'method': [
        'cooperative-plan input-work-bytes counts actual planned input payload pages once, not physical read-plus-write traffic.',
        'Merge start/end come from producers.begin and merge-retire-delete timestamps. Actual inputs come from free-inputs, linked to earlier output generations; output counts come from route-flip sweep.',
        'Integrate each one-second IoAccount class rate over its logged elapsed_ms delta. Loading stops at the last sample emitted before Load throughput. Rates and milliseconds are rounded, and this cutoff differs from the true phase boundary by about a second. These are approximate accounted compaction bytes, not exact per-job device attribution.',
        'Separate device samples independently establish load +734GB, workload -1411GB, whole run -677GB in the repeat. They include all I/O classes and metadata.',
    ],
    'runs': {},
    'limitations': [
        'A few interleaved L1 log lines omit parseable input lists or output counts. All L3-L5 input lists and output counts, all cooperative-plan sizes, and all merge start/end timestamps in the parsed histories are present.',
        'There are no per-job cumulative device counters at the exact load boundary. Do not assign exact fractions of the old crossing merge to loading based on elapsed-time ratios.',
        'Whole-run savings do not establish identical final layouts or eliminate the measured load regression.',
        'The predicate compares the resident against a full K-run output estimated from the N currently available runs. For N=K-1 this is not the sum of those N inputs; the alternative independent path can combine upstream inputs to produce the missing Kth contribution. Do not call this extrapolation an implementation error without evaluating that actual alternative.',
    ],
    'remaining_issue': 'The local resident-size decision and the count-based promotion/deepening decision jointly change when expensive lower-level passes become required. Preserve the useful elimination of repeated L3 rewrites while addressing that interaction; postponing the same work into A alone would not establish an improvement.',
}
for name, d in D.items():
    jobs = d['jobs']
    assert all('start_us' in j and 'end_us' in j for j in jobs)
    assert all('inputs' in j and 'output_records' in j for j in jobs if j['out_tier'] >= 3)
    sums = dict.fromkeys(('ingest_Bps','flush_Bps','cmp_rd_Bps','cmp_wr_Bps'), 0.0)
    previous_ms = 0
    count = 0
    max_gap_ms = 0
    load = None
    for line in Path(d['log']).open():
        if line.startswith('Load throughput'):
            load = {'through_elapsed_ms': previous_ms, 'samples': count,
                    'integrated_GB': {k: v/1e9 for k,v in sums.items()}}
        if '[merge-smoothing]' in line:
            fields = dict(re.findall(r'(\w+)=(\S+)', line))
            current_ms = int(fields['elapsed_ms'])
            delta = current_ms - previous_ms
            assert 0 < delta < 1100, (name, previous_ms, current_ms)
            max_gap_ms = max(max_gap_ms, delta)
            for key in sums:
                sums[key] += float(fields[key])*delta/1000
            previous_ms = current_ms
            count += 1
    assert load is not None
    claims = []
    for event in d['events']:
        if 'fold-claim ' not in event['text']:
            continue
        fields = {k: int(v) for k,v in re.findall(r'([\w-]+)=(\d+)', event['text'])}
        job = next(j for j in jobs if j['plan_line'] > event['line'] and j['out_tier'] == fields['destination-tier'])
        claims.append({'claim_line': event['line'], 'text': event['text'],
                       'merge_index': job['index'], 'start_seconds': job['start_seconds'],
                       'resident_GB': fields['resident-pages']*4096/1e9,
                       'incoming_GB': fields['incoming-pages']*4096/1e9})
    bottom = [j for j in jobs if j['out_tier'] == 5]
    assert len(bottom) == 1
    bottom = bottom[0]
    following = next(j for j in jobs if j['out_tier'] == 4 and j['start_us'] > bottom['start_us'])
    boundary = (d['workload_start_us']-d['load_start_us'])/1e6
    result['runs'][name] = {
        'log': d['log'], 'load_boundary_seconds': boundary,
        'load_class_counters': load,
        'whole_class_counters_GB': {k: v/1e9 for k,v in sums.items()},
        'maximum_sample_gap_ms': max_gap_ms,
        'claims': claims,
        'promotion_to_L5': bottom,
        'following_promotion_to_L4': following,
        'input_payload_GB_by_output_tier': {
            t: sum(j['input_bytes'] for j in jobs if j['out_tier'] == t)/1e9
            for t in range(1,6)},
        'input_payload_GB_in_merges_fully_completed_during_load_by_output_tier': {
            t: sum(j['input_bytes'] for j in jobs if j['out_tier'] == t and j['end_seconds'] < boundary)/1e9
            for t in range(1,6)},
    }
before = result['runs']['before']
after = result['runs']['repeat_after']
result['repeat_minus_before'] = {
    'load_accounted_compaction_GB': sum(after['load_class_counters']['integrated_GB'][k] - before['load_class_counters']['integrated_GB'][k] for k in ('cmp_rd_Bps','cmp_wr_Bps')),
    'whole_accounted_compaction_GB': sum(after['whole_class_counters_GB'][k] - before['whole_class_counters_GB'][k] for k in ('cmp_rd_Bps','cmp_wr_Bps')),
    'whole_planned_input_payload_GB': sum(after['input_payload_GB_by_output_tier'].values())-sum(before['input_payload_GB_by_output_tier'].values()),
}
for dest in DEST:
    (dest/'size-distance-v23-load-merge-diagnosis.json').write_text(json.dumps(result, indent=2)+'\n')
print(json.dumps(result['repeat_minus_before'], indent=2))
