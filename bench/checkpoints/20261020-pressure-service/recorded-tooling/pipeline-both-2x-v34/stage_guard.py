"""Exact aggregate-and-preferred-budget A plan; execution selection belongs to the root."""
import sys
import subprocess
from frozen import B, R, S, digest, load, read

P = B  # The unchanged runner reads the qualified build from P.parent.
sys.dont_write_bytecode = True
sys.path.insert(0, str(B))
sys.path.insert(0, str(R))


def validate_plan(name):
    assert name == 'a5b', 'only representative A is staged'
    series = read(S / 'plan.json')
    assert series['order'] == ['a5b'] and series['automatic_advancement'] is False
    assert series['records'] == 5000000000 and series['operations'] == {'A': 1000000000}
    assert series['wal'] == 'off'
    assert series['parameter_changes'] == {
        'axiom.memtable_pipeline_budget_bytes': {'from': 637534208, 'to': 1275068416},
        'axiom.memtable_bytes': {'from': 11960320, 'to': 23920640}}
    inputs = read(S / 'derivation-inputs.json')
    base_path = B / name / 'plan.json'
    assert digest(base_path) == inputs['sha256'][str(base_path)]
    base = read(base_path)
    packet = S / name
    plan = read(packet / 'plan.json')
    namespace = 'axiom-ycsb-a5b-pipeline-both-2x-v34.20261023'
    replacements = {
        'axiom.dbpath': str(packet / 'logical-db'),
        'axiom.routing_samples_path': str(packet / 'routing-samples.tsv'),
        'axiom.memory_samples_path': str(packet / 'memory-samples.tsv'),
        'axiom.storage_namespace': namespace,
        'axiom.memtable_pipeline_budget_bytes': '1275068416',
        'axiom.memtable_bytes': '23920640',
    }
    expected = [arg.partition('=')[0] + '=' + replacements[arg.partition('=')[0]]
                if arg.partition('=')[0] in replacements else arg for arg in base['argv']]
    expected[expected.index('-P') + 1] = str(packet / 'workload.properties')
    assert plan['argv'] == expected, 'only both authorized memtable capacities and isolated output paths may differ'
    assert plan['namespace'] == namespace and plan['packet'] == str(packet)
    config = base['expected_configuration'].replace(
        'memtable_pipeline_budget_bytes=637534208 ', 'memtable_pipeline_budget_bytes=1275068416 ', 1).replace(
        'memtable_bytes_per_shard=11960320 ', 'memtable_bytes_per_shard=23920640 ', 1)
    assert plan['expected_configuration'] == config
    allowed = {'argv', 'packet', 'namespace', 'expected_configuration', 'authorization',
               'candidate', 'derived_from', 'state'}
    assert set(plan) == set(base)
    for key in set(base) - allowed:
        assert plan[key] == base[key], 'forbidden plan drift: ' + key
    assert plan['candidate'] == 'pipeline-both-2x-v34'
    assert plan['derived_from'] == str(base_path)
    assert digest(packet / 'workload.properties') == base['properties_sha256']
    return plan


def verify_references():
    for name, expected in read(S / 'manifest.json')['files'].items():
        assert digest(S / name) == expected, 'staged tooling changed: ' + name
    inputs = read(S / 'derivation-inputs.json')
    for path, expected in inputs['sha256'].items():
        assert digest(path) == expected, 'inherited input changed: ' + path
    # The original source/build/qualification gate is reused without editing it.
    import validate_plan as base_guard
    base_guard.verify_references()
    assert read(R / 'pipeline-profile-v32/qualification-status.json')['state'] == 'PASS'
    plan = validate_plan('a5b')
    assert digest(plan['argv'][0]) == inputs['binary_sha256'] == 'bb982ba6a6c0c3dccf6de3502bc827d409fffbc5e05ed7eaf2b2cb904d7a24fd'


def validate_arm_predecessor(name):
    assert name == 'a5b'
    selection = read(S / 'execution-selection.json')
    assert selection['state'] == 'READY', 'root has not selected this experiment for execution'
    assert selection['current_full_A_verified_and_archived'] is True
    assert selection['parent_sequence_paused_or_finished'] is True
    # The shared benchmark flock and inherited fuser check also remain in force.
    import validate_plan as base_guard
    base_guard.validate_completed_arm('a5b')
    status = read(B / 'series-status.json')
    assert status['state'] in ('PAUSED', 'PASS'), 'full campaign must release device scheduling first'
    validate_cancelled_predecessor()


def validate_cancelled_predecessor():
    import validate_plan as base_guard
    previous = R / 'pipeline-budget-2x-v33'
    receipt = read(previous / 'cancellation-final.json')
    assert receipt['state'] == receipt['permission_restore'] == 'PASS'
    assert receipt['native_gone'] is True and receipt['controller_gone'] is True
    archive = receipt['archive']
    assert archive['state'] == 'VERIFIED' and digest(archive['archive']) == archive['sha256']
    deletion = receipt['deletion']
    assert deletion['state'] == 'PASS' and deletion['other_files_unchanged'] is True
    assert deletion['namespace'] == 'axiom-ycsb-a5b-pipeline-budget-2x-v33.20261023'
    unit = 'axiom-ycsb-eval-static-a5b-pipeline-budget-2x-v33.service'
    assert subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value'], text=True).strip() == '0'
    assert subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', 'ActiveState', '--value'], text=True).strip() in ('inactive', 'failed')
    for prefix in ('', 'reopen-'):
        identity = previous / 'a5b' / (prefix + 'native-identity.json')
        if identity.exists():
            base_guard.prior.require_gone(read(identity))
