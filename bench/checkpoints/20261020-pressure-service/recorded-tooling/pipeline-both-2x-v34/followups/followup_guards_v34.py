"""Exactly two approved capacity changes; explicit accepted predecessors."""
import copy
from pathlib import Path
import subprocess
import sys
from frozen import B, P34, Q, R, S, digest, load, read

P = B  # Inherited YCSB runner reads the qualified build from P.parent.
sys.dont_write_bytecode = True


def validate_plan(name='e5b'):
    assert name == 'e5b', 'only E is staged in this YCSB followup'
    series = read(S / 'plan.json')
    assert series['order'] == ['e5b'] and series['automatic_advancement'] is False
    assert series['records'] == 5000000000 and series['operations'] == {'E': 200000000}
    assert series['wal'] == 'off'
    base_path = B / 'e5b/plan.json'
    assert digest(base_path) == read(S / 'derivation-inputs.json')['sha256'][str(base_path)]
    base = read(base_path); plan = read(S / 'e5b/plan.json'); packet = S / 'e5b'
    namespace = 'axiom-ycsb-e5b-pipeline-both-2x-v34.20261023'
    changes = {'axiom.dbpath': str(packet / 'logical-db'),
               'axiom.routing_samples_path': str(packet / 'routing-samples.tsv'),
               'axiom.memory_samples_path': str(packet / 'memory-samples.tsv'),
               'axiom.storage_namespace': namespace,
               'axiom.memtable_pipeline_budget_bytes': '1275068416',
               'axiom.memtable_bytes': '23920640'}
    expected = [arg.partition('=')[0] + '=' + changes[arg.partition('=')[0]]
                if arg.partition('=')[0] in changes else arg for arg in base['argv']]
    expected[expected.index('-P') + 1] = str(packet / 'workload.properties')
    assert plan['argv'] == expected, 'E command drift beyond the two approved capacities/paths'
    assert plan['namespace'] == namespace and plan['packet'] == str(packet)
    assert plan['expected_configuration'] == base['expected_configuration'].replace(
        'memtable_bytes_per_shard=11960320 ', 'memtable_bytes_per_shard=23920640 ', 1).replace(
        'memtable_pipeline_budget_bytes=637534208 ', 'memtable_pipeline_budget_bytes=1275068416 ', 1)
    allowed = {'argv', 'packet', 'namespace', 'expected_configuration', 'authorization', 'candidate', 'derived_from', 'state'}
    assert set(plan) == set(base)
    assert all(plan[key] == base[key] for key in set(base) - allowed), 'E inherited configuration changed'
    assert plan['candidate'] == 'pipeline-both-2x-v34-followups' and plan['derived_from'] == str(base_path)
    assert digest(packet / 'workload.properties') == base['properties_sha256']
    return plan


def validate_tx_plan():
    base = read(Q / 'tx/plan.json'); plan = read(S / 'tx/plan.json')
    expected = [arg.replace(str(Q / 'tx'), str(S / 'tx')).replace(
        'axiom-durable-tx-v32.20261023', 'axiom-durable-tx-both-2x-v34.20261023') for arg in base['argv']]
    assert plan['argv'] == expected, 'TX command or protocol changed'
    assert plan['environment'] == base['environment'], 'TX environment changed'
    assert plan['binary_sha256'] == base['binary_sha256'] == 'a18bcaec80000e3213c5bdfdb8e301de643a78cdeb2d2c2f15e10011ff969405'
    assert plan['argv'][plan['argv'].index('--durability') + 1] == 'sync'
    profile = copy.deepcopy(read(Q / 'tx/snapshot_production_profile.json'))
    profile['engines']['axiom'].update(memtable_bytes=1275068416, write_buffer_bytes=23920640)
    assert read(S / 'tx/snapshot_production_profile.json') == profile, 'TX profile differs beyond two capacities'
    assert (S / 'tx/relational_mixed_profile.json').read_bytes() == (Q / 'tx/relational_mixed_profile.json').read_bytes()
    mixed = read(S / 'tx/relational_mixed_profile.json')
    assert mixed['transaction_callers'] == 96 and mixed['warmup_seconds'] == 600 and mixed['measurement_seconds'] == 1800
    assert mixed['weights'] == {'new-order': 45, 'payment': 43, 'order-status': 4, 'delivery': 4, 'stock-level': 4}
    baseline = read(Q / 'tx/summary.json')
    assert plan['baseline'] == str(Q / 'tx/summary.json')
    assert plan['baseline_committed_s'] == baseline['committed_s'] and plan['baseline_peak_rss_kib'] == baseline['peak_rss_kib']
    return plan


def verify_sources():
    for name, expected in read(S / 'manifest.json')['files'].items():
        assert digest(S / name) == expected, 'staged followup changed: ' + name
    for path, expected in read(S / 'derivation-inputs.json')['sha256'].items():
        assert digest(path) == expected, 'inherited input changed: ' + path
    prior = load('v34_prior_guards', Q / 'followup_guards.py')
    prior.verify_sources()
    assert digest(validate_plan()['argv'][0]) == read(S / 'derivation-inputs.json')['ycsb_sha256']
    assert digest(validate_tx_plan()['argv'][0]) == read(S / 'derivation-inputs.json')['tx_sha256']
    assert (S / 'native-build.json').read_bytes() == (Q / 'native-build.json').read_bytes()


verify_references = verify_sources


def require_gone(identity):
    path = Path('/proc') / str(identity['native_pid']) / 'stat'
    assert not path.exists() or int(path.read_text().rsplit(')', 1)[1].split()[19]) != identity['native_start_ticks'], 'native identity remains active'


def completed_ycsb(packet, name):
    assert read(packet / 'acceptance.json')['state'] == 'ACCEPTED', name + ' performance is not accepted'
    plan = read(packet / 'plan.json'); result = read(packet / 'run-status.json')
    assert result['state'] == result['permission_restore'] == result['native_and_reopen'] == 'PASS'
    assert result['unit'] == 'axiom-ycsb-eval-static-' + name + '-pipeline-both-2x-v34.service'
    assert subprocess.check_output(['systemctl', '--user', 'show', result['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0'
    for prefix in ('', 'reopen-'):
        require_gone(read(packet / (prefix + 'native-identity.json')))
        assert read(packet / (prefix + 'native-result.json'))['returncode'] == 0
    summary = read(packet / 'summary.json')
    assert summary['state'] == summary['reopen'] == 'PASS' and summary['retained_files_unchanged'] is True
    assert summary['effective_configuration'] == plan['expected_configuration']
    assert summary['exit_status'] == 0 and not summary['errors']
    assert summary['phases']['load']['operations'] == plan['records'] and summary['phases']['run']['operations'] == plan['operations']
    assert summary['sharing_validation']['state'] == 'PASS'
    archive = read(packet / 'archive.json')
    assert archive['state'] == 'VERIFIED' and digest(archive['archive']) == archive['sha256']
    deletion = read(packet / 'deletion.json')
    assert deletion['state'] == 'PASS' and deletion['namespace'] == plan['namespace'] and deletion['other_files_unchanged'] is True


def validate_A():
    completed_ycsb(P34 / 'a5b', 'a5b')
    assert read(B / 'series-status.json')['state'] in ('PAUSED', 'PASS')


def validate_arm_predecessor(name):
    assert name == 'e5b'
    assert read(S / 'execution-selection.json')['e5b'] == 'READY', 'root has not selected E'
    validate_A()


def validate_tx_predecessors():
    assert read(S / 'execution-selection.json')['tx'] == 'READY', 'root has not selected TX'
    validate_A()
    completed_ycsb(S / 'e5b', 'e5b')
