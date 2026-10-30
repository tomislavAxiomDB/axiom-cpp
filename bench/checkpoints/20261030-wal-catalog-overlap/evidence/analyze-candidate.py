#!/usr/bin/env python3
"""Compare overlapped WAL/catalog durability with the retained accepted transaction-storage baseline."""
import importlib.util
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parent
MODULE = ROOT / 'source/bench/relational/analyze_api_cost.py'
spec = importlib.util.spec_from_file_location('api_cost', MODULE)
api = importlib.util.module_from_spec(spec)
spec.loader.exec_module(api)
inputs = api.Inputs()
status = inputs.read(ROOT / 'representative-axiom-r1/run-status.json')
assert status['state'] == 'PASS' and status['permission_restore'] == 'PASS', status
prior = inputs.read(Path('/mnt/ebs-archive/axiom-relational-tx-storage.20261030/comparison-analysis.json'))
arms = dict(prior['arms'])
arms['wal_catalog_overlap'] = api.read_arm(inputs, ROOT / 'representative-axiom-r1', False, os.sysconf('SC_CLK_TCK'))

def metrics(arm):
    m, cost = arm['measurement'], arm['sampled_measurement_cost']
    c, engine = arm['completion'], arm['engine_counters']
    result = {
        'load_seconds': arm['load']['seconds'],
        'load_entries_s': arm['load']['entries_s'],
        'committed_s': m['committed_s'],
        'committed': m['committed'],
        'peak_rss_kib': c.get('peak_client_rss_kib', c.get('peak_rss_kib')),
        'process_cpu_us_per_commit': cost['process_cpu_us_per_committed'],
        'average_process_cores': cost['process_average_cores'],
        'mixed_end_routing_bytes_without_fences': engine['after']['routing_bytes_without_fences'],
        'mixed_end_routing_bits_per_entry_without_fences': engine['after']['routing_bpe_without_fences'],
        'mixed_end_physical_route_entries': engine['after']['physical_route_entries'],
        'false_candidates_per_commit_warmup_and_measurement': engine['per_committed']['false_probes'],
        'single_get_device_ops_per_commit_warmup_and_measurement': engine['per_committed']['get_device_ops'],
        'scan_and_multiget_device_ops_per_commit_warmup_and_measurement': engine['per_committed']['scan_device_ops'],
    }
    result.update({'committed_latency_' + key: value for key, value in m['latency_committed'].items() if key != 'count'})
    result.update({'device_' + key + '_per_commit': value for key, value in cost['host_device_per_committed'].items()})
    return result

table = {name: metrics(arm) for name, arm in arms.items()}
maintenance = {}
lifecycle = {}
storage = {}
for name, arm in arms.items():
    filename = 'diagnostic.jsonl' if name == 'hand_managed' else 'run.jsonl'
    maintenance[name] = [row for row in inputs.events(Path(arm['packet']) / filename)
                         if row.get('event') in ('maintenance', 'validation')]
    packet = Path(arm['packet'])
    if (packet / 'run-result.json').exists():
        lifecycle[name] = inputs.read(packet / 'run-result.json')
    before = inputs.read(packet / 'catalog-before.json')
    after = inputs.read(packet / 'catalog-after.json')
    assert all(after['nodes'].get(k) == v for k, v in before['nodes'].items()), name
    created = {k: v for k, v in after['nodes'].items() if k not in before['nodes']}
    namespaces = sorted({k.split('/')[0] for k in created})
    assert len(namespaces) == 1, (name, namespaces)
    unit = after['info']['unit_bytes']
    # Each allocation pair owns a 1-MiB unit. Its bitmap tracks written 4-KiB
    # pages inside that unit, not additional allocated units.
    units = [index for v in created.values() for index, _ in v['allocations']]
    assert len(set(units)) == len(units), name
    allocated = len(units) * unit
    assert allocated == after['allocated_bytes'] - before['allocated_bytes'], name
    storage[name] = {
        'namespace': namespaces[0], 'nodes': len(created),
        'retained_nodes_verified_unchanged': len(before['nodes']),
        'allocated_bytes': allocated,
        'logical_file_bytes': sum(v['size'] for v in created.values() if not v['directory']),
        'scope': 'Whole new raw namespace after final close, including data, routing, metadata and retained WAL; global-pool retained databases excluded.',
        'comparison_limit': 'Fixed-time workloads complete different write counts and finish at different compaction states; not a same-state compression ratio.',
    }
    del before, after, created
comparisons = {name: {key: (table['wal_catalog_overlap'][key] / value - 1) * 100
                      for key, value in values.items() if value}
               for name, values in table.items() if name != 'wal_catalog_overlap'}
result = {
    'state': 'PASS',
    'analysis_script_sha256': api.digest(Path(__file__)),
    'reused_analysis_module_sha256': api.digest(MODULE),
    'input_sha256': inputs.files,
    'metrics': table,
    'wal_catalog_overlap_change_percent_against': comparisons,
    'maintenance_and_validation': maintenance,
    'native_lifecycle': lifecycle,
    'final_namespace_storage': storage,
    'arms': arms,
    'limitations': [
        'Candidate is the full representative lifecycle with no planned external profiling; use launch/monitor receipts to verify.',
        'Same workload, engine settings and compiler flags; independent runs do not isolate machine variation.',
        'The wal_catalog_overlap candidate differs from the completed tx_storage baseline in preparing the private pool catalog body concurrently with the captured WAL data prefix; acknowledgement retains completion checks and both durability barriers. The accepted compact transaction storage is preserved. The harness, workload, resource profile, TRLMap and compiler flags are unchanged. Older controls remain historical context.',
        'CPU and device costs use approximately 1799 seconds of samples normalized by full-phase throughput; see each sampled interval.',
        'Engine counter deltas include warmup and measurement. scan_device_ops also includes MultiGet physical waves.',
        'Routing bits per entry exclude fences. False candidates per commit are not a measured absent-query FPR.',
        'Fixed-duration runs complete different numbers of writes; final sizes and routing populations are not equal datasets.',
        'Shared-pool allocations include retained databases and are not this namespace physical storage size.',
        'Foreign-key constraints are absent from the representative workload; focused correctness tests cover primary-parent reuse but do not establish FK throughput.',
    ],
}
target = ROOT / 'comparison-analysis.json'
target.write_text(json.dumps(result, indent=2, sort_keys=True) + '\n')
print(json.dumps({'output': str(target), 'candidate': table['wal_catalog_overlap'], 'changes_vs_previous': comparisons['tx_storage']}, indent=2))
