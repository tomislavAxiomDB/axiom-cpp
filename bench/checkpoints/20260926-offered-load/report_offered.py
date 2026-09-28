#!/usr/bin/env python3
"""Preserve full response-time curves without hiding rejections or late work."""
import json
import pathlib
import sys


def report(root, arm):
    data = json.loads((root / 'summary.json').read_text())
    assert data['validation'] == 'PASS'
    resource = data.get('whole_process_resources', {})
    with (root / 'OFFERED-RESULTS.md').open('x') as out:
        out.write(f'# {arm}: offered-load curve\n\nLoad {data["load_inserts_s"]:,.0f} inserts/s; '
                  f'cleanup {data["complete"]["cleanup_seconds"]:.6f}s.\n\n')
        out.write('One chronological offered-rate trial on a continuously open database. Earlier backlog, cache '
                  'and maintenance carry forward. Completed counts include late accepted work; '
                  'they are not per-window throughput. Rejections are separate outcomes.\n\n')
        out.write('| Target tx/s | Class | Offered | Completed | Rejected | Response p99 µs | p99.9 µs | '
                  'Execution p99 µs | Producer p99 µs | Generator qualified |\n')
        out.write('|---:|---|' + '---:|' * 7 + '---|\n')
        for p in data['phases']:
            for op, m in p['offered_metrics'].items():
                if not m['offered']:
                    continue
                out.write(f'| {p["target_rate"]:,} | {op} | {m["offered"]:,} | {m["completed"]:,} | '
                     f'{m["rejected"]:,} | {m["response"]["p99_us"]:,} | {m["response"]["p999_us"]:,} | '
                     f'{m["execution"]["p99_us"]:,} | {m["producer_lag"]["p99_us"]:,} | '
                     f'{p["generator_qualified"]} |\n')
        out.write('\n100µs producer-p99 limit is a measurement-qualification rule, not an application SLO. '
                  'Unqualified points remain in the record and cannot establish engine-only tails.\n\n')
        out.write('Whole-process resource evidence:\n\n```json\n' + json.dumps(resource, indent=2) + '\n```\n')
        if data['config'].get('missing_get_percent', 0):
            out.write('\nMissing-query share: ' + str(data['config']['missing_get_percent']) +
                '%. READ_MISS means a designated absent query confirmed as native NotFound with no '
                'returned payload, not an ignored error. Stored/positive keys remain8bytes; negative '
                'queries append0xa5 and are9bytes. This query-width difference and additional driver '
                'status accounting distinguish the slice from the existing0% controls.\n')
        if data.get('load_value_sizes'):
            key_description = (f'{data["config"].get("key_bytes", 8)}-byte key' if
                data['config'].get('key_bytes', 8) is not None else 'variable16..256-byte key')
            out.write('\nValue model: `' + data['config']['value_length_model'] + '`. '
                      f'Field lengths exclude the {key_description} and14-byte row serialization overhead. '
                      'Native-call size-group latency uses log2 microsecond bounds, not exact HDR percentiles.\n\n')
            out.write('| Stage | Direction | Fields | Mean bytes | p50 | p95 | p99 | Maximum |\n')
            out.write('|---|---|---:|---:|---:|---:|---:|---:|\n')
            stages = [('load', data['load_value_sizes'])] + [
                (str(p['slot']) + ':' + p['name'], p['value_sizes']) for p in data['phases']]
            for stage, sizes in stages:
                for direction in ('supplied', 'returned'):
                    s = sizes[direction]
                    if s['count']:
                        out.write(f'| {stage} | {direction} | {s["count"]:,} | {s["mean"]:.4f} | '
                                  f'{s["p50"]} | {s["p95"]} | {s["p99"]} | {s["max"]} |\n')
        if data['config'].get('workload_model') == 'mixgraph-growth-variable':
            out.write('\nSynthetic growing/variable-KV extension, not unchanged published MixGraph. '
                '83%Get/7%overwrite/7%new insert/3%scan; point reads/overwrites select initial keys, '
                'scans include successful interleaved new inserts. Keys are immutable coordinate prefixes '
                'with deterministic variable padding. No latest-insert point-locality claim.\n\n')
            out.write('| Stage | Supplied native-call keys | Mean key bytes | Exact length counts |\n|---|---:|---:|---|\n')
            for slot in data['final']['slots']:
                hist = slot['value_sizes']['key_lengths']; n = sum(hist.values())
                total = sum(int(k)*v for k,v in hist.items())
                out.write(f'| {slot["slot"]} | {n:,} | {total/n if n else 0:.6f} | {json.dumps(hist,sort_keys=True)} |\n')
    # Retain interval counts by admission phase/operation. These are cumulative
    # atomic live counters, not a simultaneous histogram/counter snapshot.
    with (root / 'offered-intervals.jsonl').open('x') as out:
        previous = {}
        prior_ns = 0
        with (root / 'phases.jsonl').open() as source:
            for line in source:
                event = json.loads(line)
                if event['event'] not in ('offered_sample', 'offered_final'):
                    continue
                elapsed = event['elapsed_ns']
                dt = elapsed-prior_ns
                if dt <= 0:
                    continue
                for s in event['slots']:
                    for op, m in s['ops'].items():
                        key = (s['slot'], op)
                        before = previous.get(key, {})
                        delta = {k: m[k]-before.get(k, 0) for k in ('offered', 'accepted', 'rejected', 'completed')}
                        assert all(v >= 0 for v in delta.values())
                        if any(delta.values()):
                            out.write(json.dumps(dict(elapsed_ns=elapsed, interval_ns=dt, slot=s['slot'],
                                 operation=op, completed_tx_s=delta['completed']*1e9/dt, **delta)) + '\n')
                        previous[key] = m
                prior_ns = elapsed
    return dict(root=str(root), arm=arm, load_inserts_s=data['load_inserts_s'], phases=data['phases'],
                complete=data['complete'], whole_process_resources=resource,
                config=data['config'], load=data['load'], load_value_sizes=data.get('load_value_sizes'))


if __name__ == '__main__':
    report(pathlib.Path(sys.argv[1]), sys.argv[2])
