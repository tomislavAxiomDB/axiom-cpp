"""Preserve all representative checksum comparisons without selecting a favorable control."""
from pathlib import Path
import datetime, hashlib, json, os, subprocess
import candidate_guards as guards

P = Path(__file__).resolve().parent
OLD = Path('/mnt/ebs-archive/axiom-refresh-delete.20261027')
def read(path): return json.loads(path.read_text())
def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def pair(value, reference):
    return {'candidate': value, 'reference': reference,
            'change_percent': (value / reference - 1) * 100 if reference else None}
def tx_lifecycle(packet):
    path = packet/'resources.jsonl'
    with path.open() as stream: first = json.loads(next(stream))
    with path.open('rb') as stream:
        stream.seek(max(0, path.stat().st_size - 65536))
        lines = stream.read().decode().splitlines()
    last = next(json.loads(line) for line in reversed(lines) if line.startswith('{'))
    begin, validations = None, []
    for line in (packet/'diagnostic.jsonl').open():
        row = json.loads(line)
        if row.get('event') == 'mixed-begin': begin = row
        if row.get('event') == 'validation':
            assert row['status'] == 'PASS'
            validations.append(row['seconds'])
    assert len(validations) == 3 and begin
    return {'sampled_native_seconds': (last['monotonic_ns'] - first['monotonic_ns']) / 1e9,
            'sampled_post_measurement_tail_seconds': (last['monotonic_ns'] - begin['measurement_end_monotonic_ns']) / 1e9,
            'validation_seconds_initial_post_measurement_reopened': validations,
            'tail_scope': 'Post-measurement model validation, close, reopen and reopened validation; final resource sampling has approximately one-second granularity.'}

guards.verify_references()
guards.preflight_host()
report = {'state': 'IMPLEMENTED_AND_BENCHMARKED',
          'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
          'objective': 'Simple, efficient page checksums followed by unchanged representative TX, A5B and E5B benchmarks.',
          'parent_product_complete': False, 'configuration_changes': {},
          'qualification': read(P/'qualification-status.json'),
          'source_manifest_sha256': sha(P/'candidate-manifest.json'),
          'binary_sha256': read(P/'benchmark-build.json')['binaries'],
          'runs': {}, 'comparisons': {}, 'e_retained_runs': []}

comparisons = {'tx': [('historical_v32', guards.REFERENCES['tx']), ('accepted_pre_checksum', OLD/'tx')],
               'a5b': [('historical_v37', guards.REFERENCES['a5b']), ('accepted_pre_checksum', OLD/'a5b')],
               'e5b': [('historical_v37', guards.REFERENCES['e5b']), ('pre_checksum_first', OLD/'e5b'),
                        ('fresh_v37_control', OLD/'control-proposal/e5b'), ('accepted_pre_checksum_repeat', OLD/'candidate-repeat/e5b')]}
for name in ('tx', 'a5b', 'e5b'):
    packet = P/name
    status, summary = read(packet/'run-status.json'), read(packet/'summary.json')
    assert status['state'] == status['permission_restore'] == summary['state'] == 'PASS'
    assert read(packet/'deletion.json')['state'] == 'PASS'
    guards.require_gone(status)
    assert subprocess.check_output(['systemctl', '--user', 'show', status['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0'
    if name == 'tx': assert read(packet/'cleanup-final.json')['state'] == 'PASS'
    else:
        assert summary['reopen'] == 'PASS'
        assert read(packet/'transient-bound-check.json')['state'] == 'PASS'
    report['runs'][name] = {'packet': str(packet), 'summary_sha256': sha(packet/'summary.json'),
                            'status': status, 'summary': summary, 'deletion': read(packet/'deletion.json')}
    report['comparisons'][name] = {}
    for label, reference in comparisons[name]:
        output = 'comparison-' + label + '.json'
        result = subprocess.run(['python3', '-B', str(P/'compare.py'), name, str(reference), output], capture_output=True, text=True)
        assert result.returncode == 0, result.stderr
        report['comparisons'][name][label] = read(packet/output)
        if name == 'e5b':
            baseline = read(reference/'summary.json')
            report['e_retained_runs'].append({'label': label, 'packet': str(reference), 'phases': baseline['phases'],
                                             'peak_rss_kib': baseline['peak_rss_kib'], 'final_latency_line': baseline['final_latency_line']})
report['tx_lifecycle'] = {'candidate': tx_lifecycle(P/'tx'), 'accepted_pre_checksum': tx_lifecycle(OLD/'tx'),
                          'historical_v32': tx_lifecycle(guards.REFERENCES['tx'])}
candidate_life, prior_life = report['tx_lifecycle']['candidate'], report['tx_lifecycle']['accepted_pre_checksum']
report['tx_lifecycle_comparison'] = {key: pair(candidate_life[key], prior_life[key]) for key in
                                    ('sampled_native_seconds', 'sampled_post_measurement_tail_seconds')}
report['implementation'] = {'page_bytes': 4096, 'checksum_bytes': 4, 'algorithm': 'Low 32 bits of existing XXH3-64 over bytes [0,4092)',
    'work': 'One finalization per output page; one verification per storage-read page before decoding/cache admission; verified cache hits are not rehashed.',
    'new_per_page_state': False, 'new_per_key_state': False, 'new_checksum_io': False,
    'compatibility': 'New readers accept legacy and checksummed runs. AXFNUM02 on the existing file-number reservation makes the old binary refuse safely before recovery cleanup.',
    'limits': 'A 32-bit non-cryptographic checksum detects byte corruption probabilistically; it does not authenticate pages or detect whole valid-page swaps by identity.'}
report['interpretation'] = [
    'TX committed throughput is effectively unchanged versus the accepted pre-checksum run; p99 and p99.9 histogram bounds are unchanged.',
    'A throughput is 2.85% lower than the accepted pre-checksum run, including 2.79% lower throughput when cleanup is included. This measured negative result is retained.',
    'E is compared against both prior deletion runs and both v37 controls, including the accepted repeat. No favorable control is selected as sole evidence.',
    'TX post-measurement validation/close/reopen tail and maximum latency increased versus the accepted run; all lifecycle timing and latency comparisons remain explicit.',
    'These independent single runs cannot isolate a small checksum cost from run variation. The closest retained representative controls also precede durability hardening.',
    'The established A/E cache floors are large: 69614 MiB and 82202 MiB, with the same 2432 MiB pipeline. These results do not establish small-cache performance.',
    'Correctness and the requested benchmark sequence are complete; zero overhead, statistical equivalence and the broader publishable-product objective are not claimed.'
]
report['provenance'] = {'source_and_tooling_integrity': 'PASS before any post-run documentation update',
    'device_permissions': 'root:disk 0660', 'retained_pool_nodes': 5905, 'retained_allocated_bytes': 184707710976,
    'shared_harness': 'Unchanged', 'native_tests_during_representative_runs': False,
    'device_time_counters': 'Known discontinuities make derived device latency/inflight estimates unsuitable; none are used here.'}
(P/'performance-analysis.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps({'state': report['state'], 'runs': {name: {'rate': data['summary'].get('committed_s', data['summary'].get('phases', {}).get('run', {}).get('ops_s')), 'peak_rss_kib': data['summary']['peak_rss_kib']} for name, data in report['runs'].items()}, 'tx_lifecycle_comparison': report['tx_lifecycle_comparison']}, indent=2))
