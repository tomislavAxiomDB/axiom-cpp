#!/usr/bin/env python3
"""Read/update/memory evidence for three completed relational engine arms."""
import argparse
import json
from pathlib import Path
from summarize import read, summarize, windows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('campaign', type=Path)
    parser.add_argument('--postgres-packet', type=Path, help='Explicit bounded replacement after the requested stop')
    parser.add_argument('--postgres-6gib-packet', type=Path, help='Additional completed point with the same SQL settings and a 6 GiB total cap')
    parser.add_argument('--partial-postgres-packet', type=Path, help='User-interrupted point, kept separate from completed results')
    parser.add_argument('--innodb-packet', type=Path, help='Completed same-version MariaDB/InnoDB extension')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    results = {}
    packets = {name: args.campaign/('representative-'+name) for name in ('axiom','myrocks','postgresql')}
    if args.postgres_packet:
        packets['postgresql'] = args.postgres_packet
    if args.postgres_6gib_packet:
        packets['postgresql_6gib'] = args.postgres_6gib_packet
    if args.innodb_packet:
        packets['innodb'] = args.innodb_packet
    for name, packet in packets.items():
        result = summarize(packet)
        plan = read(packet/'plan.json')
        result['complete'] = read(packet/'summary.json')['complete']
        if (packet/'effective-memory-policy.json').exists():
            result['effective_memory_policy'] = read(packet/'effective-memory-policy.json')
        result['read_operations'] = {k:v for k,v in result['measurement']['by_type'].items()
                                     if k in ('order-status','stock-level')}
        result['update_operations'] = {k:v for k,v in result['measurement']['by_type'].items()
                                       if k not in result['read_operations']}
        if name == 'axiom':
            before, after = read(packet/'catalog-before.json'), read(packet/'catalog-after.json')
            prefix = Path(plan['axiom_path']).name+'/'
            files = [v for k,v in after['nodes'].items() if k.startswith(prefix) and not v['directory']]
            assert all(after['nodes'].get(k)==v for k,v in before['nodes'].items())
            result['storage'] = {'scope':'owned raw-pool namespace after clean close',
                'logical_bytes':sum(v['size'] for v in files),
                'allocated_bytes':after['allocated_bytes']-before['allocated_bytes'],
                'files':len(files),'retained_nodes_verified':len(before['nodes'])}
        else:
            result['storage'] = read(packet/'storage.json')
        results[name] = result
    output = {'state':'PASS','engines':results,'workload':read(args.campaign/'representative-axiom/plan.json')['shape'],
        'axiom_commit_rate_ratios':{name:results['axiom']['measurement']['committed_s']/results[name]['measurement']['committed_s']
                                   for name in results if name != 'axiom'},
        'limits':[
            'RUM observations under recorded native KV budgets; worker counts and CPU use are not equalized.',
            'Configured buffers are not total memory. Reported group memory includes processes, shared mappings and charged file cache.',
            'Any bounded replacement is identified by its packet and recorded memory policy; do not infer a common cap across engines.',
            'Axiom uses direct raw NVMe2, MyRocks direct filesystem NVMe1, PostgreSQL buffered NVMe1.',
            'MariaDB bundles RocksDB6.29.5; the prior KV reference used9.11.2. SQL transaction machinery and unexposed native knobs differ.',
            'One run per engine/resource profile in this campaign; no confidence interval or universal performance ranking.',
            'Read/update per-operation rates and latencies are within the fixed mixed workload, not isolated read-only/write-only tests.',
            'Final storage populations differ because faster engines commit more row-creating operations; totals accompany footprints.',
            'Device I/O counters are host-wide; CPU and memory cover the tracked service group.',
            'TPC-C-style business workload, not a compliant TPC-C result.'
        ]}
    if args.innodb_packet:
        output['limits'].extend([
            'InnoDB is MariaDB 11.8.6 with the shared MyRocks SQL/protocol; it is not an Oracle MySQL result.',
            'InnoDB uses an explicit 1 GiB buffer pool and disk redo capacity, native workers and recorded NVMe-derived flushing capacity; this does not prove saturation.'
        ])
    if args.partial_postgres_packet:
        packet = args.partial_postgres_packet
        partial = read(packet/'partial-analysis.json')
        assert partial['state'] == 'INTERRUPTED_BY_USER'
        events = [json.loads(line) for line in (packet/'run.jsonl').read_text().splitlines()]
        partial['throughput_windows'] = windows(events, partial['observed_measurement'])
        output['partial_postgresql'] = partial
        # Compare full 30s windows within both observations; do not compare the
        # interrupted prefix with a full-run average and call it a cap effect.
        complete = results['postgresql']
        old_plan, new_plan = read(packet/'plan.json'), read(packets['postgresql']/'plan.json')
        identity_fields = {'packet','scratch','unit','postgres_connection','seal','memory_max_bytes'}
        assert {k:v for k,v in old_plan.items() if k not in identity_fields} == {
            k:v for k,v in new_plan.items() if k not in identity_fields}, 'Cap comparison has other configuration changes'
        a, b = partial['throughput_windows']['windows'], complete['throughput_windows']['windows']
        count = min(len(a), len(b))
        assert count > 0
        old_rate = sum(row['committed_s'] for row in a[:count])/count
        new_rate = sum(row['committed_s'] for row in b[:count])/count
        output['postgresql_memory_cap_comparison'] = {
            'matched_measurement_prefix_seconds': count*30,
            'interrupted_cap_bytes': old_plan['memory_max_bytes'],
            'completed_cap_bytes': new_plan['memory_max_bytes'],
            'interrupted_prefix_committed_s': old_rate,
            'completed_prefix_committed_s': new_rate,
            'completed_vs_interrupted_prefix_percent': 100*(new_rate/old_rate-1),
            'limit': 'One observation per cap; the interrupted arm lacks final validation, full-run latency and restart verification.'}
        output['limits'].append(output['postgresql_memory_cap_comparison']['limit'])
    args.output.write_text(json.dumps(output,indent=2)+'\n')
    print(json.dumps({name:{'commits_s':r['measurement']['committed_s'],
        'mean_memory_gib':r['measurement_resources']['sampled_group_memory_mean_bytes']/2**30,
        'peak_memory_gib':r['measurement_resources']['sampled_group_memory_peak_bytes']/2**30,
        'cpu_cores':r['measurement_resources']['average_cpu_cores'],'storage':r['storage']} for name,r in results.items()},indent=2))


if __name__ == '__main__':
    main()
