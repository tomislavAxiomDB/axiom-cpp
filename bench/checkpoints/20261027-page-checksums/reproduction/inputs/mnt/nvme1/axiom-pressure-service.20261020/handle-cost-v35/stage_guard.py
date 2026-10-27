"""Fail closed on A settings, candidate identity, or incomplete predecessor lifecycle."""
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
from frozen import B, R, S, digest, read

P = S / 'a5b'  # Qualified runner reads the new candidate build from P.parent.
W = Path('/home/ubuntu/axiom-pressure-service')
BINARY = Path('/mnt/ebs-archive/axiom-handle-cost-v35-bin/ycsb')
PREVIOUS = R / 'pipeline-both-2x-v34/followups/e5b'
SOURCE_MANIFEST = R / 'source-v35-manifest.json'
ENGINE_CHANGES = {'include/trl_map.h', 'src/trl_map.cpp'}
TEST_CHANGES = {'tests/test_trl_memory_geometry.cpp', 'tests/test_trl_reachable_incoming.cpp',
                'tests/test_trl_empty_level_birth.cpp', 'tests/test_trl_lazy_widen.cpp'}
CHANGED = ENGINE_CHANGES | TEST_CHANGES
sys.dont_write_bytecode = True


def validate_plan(name):
    assert name == 'a5b', 'only representative A is staged'
    series = read(S / 'plan.json')
    assert series['order'] == ['a5b'] and series['automatic_advancement'] is False
    assert series['fresh_dataset_each_arm'] is True and series['parameter_changes'] == {}
    assert series['records'] == 5000000000 and series['operations'] == {'A': 1000000000}
    assert series['wal'] == 'off' and series['binary'] == str(BINARY)
    assert series['comparison_control_packet'] == str(B / 'a5b')
    assert series['source_manifest'] == str(SOURCE_MANIFEST)
    assert series['qualification'] == str(S / 'qualification-status.json')
    assert series['benchmark_build'] == str(S / 'benchmark-build.json')
    assert series['predecessor'] == str(PREVIOUS)
    base_path = B / name / 'plan.json'
    assert digest(base_path) == read(S / 'derivation-inputs.json')['sha256'][str(base_path)]
    base = read(base_path)
    packet = S / name
    plan = read(packet / 'plan.json')
    namespace = 'axiom-ycsb-a5b-handle-cost-v35.20261023'
    replacements = {
        'axiom.dbpath': str(packet / 'logical-db'),
        'axiom.routing_samples_path': str(packet / 'routing-samples.tsv'),
        'axiom.memory_samples_path': str(packet / 'memory-samples.tsv'),
        'axiom.storage_namespace': namespace,
    }
    expected = [arg.partition('=')[0] + '=' + replacements[arg.partition('=')[0]]
                if arg.partition('=')[0] in replacements else arg for arg in base['argv']]
    expected[0] = str(BINARY)
    expected[expected.index('-P') + 1] = str(packet / 'workload.properties')
    assert plan['argv'] == expected, 'only the candidate binary and isolated output paths may differ'
    assert plan['namespace'] == namespace and plan['packet'] == str(packet)
    allowed = {'argv', 'packet', 'namespace', 'authorization', 'candidate', 'derived_from', 'state'}
    assert set(plan) == set(base)
    for key in set(base) - allowed:
        assert plan[key] == base[key], 'forbidden plan drift: ' + key
    assert plan['candidate'] == 'handle-cost-v35'
    assert plan['derived_from'] == str(base_path)
    assert digest(packet / 'workload.properties') == base['properties_sha256']
    return plan


def verify_staging():
    manifest = read(S / 'manifest.json')
    assert manifest['state'] == 'STAGED_NO_QUALIFICATION_CLAIM'
    for name, expected in manifest['files'].items():
        assert digest(S / name) == expected, 'staged tooling changed: ' + name
    for path, expected in read(S / 'derivation-inputs.json')['sha256'].items():
        assert digest(path) == expected, 'inherited input changed: ' + path
    validate_plan('a5b')


def engine_file(name):
    return name == 'CMakeLists.txt' or name.startswith(
        ('src/', 'include/', 'tests/', 'lib/', 'third_party/', 'bench/workloads/'))


def verify_candidate_reports():
    """Used for sealing and launch; successful reports must refer to the same source."""
    build_path = S / 'benchmark-build.json'
    qualification_path = S / 'qualification-status.json'
    build = read(build_path)
    qualification = read(qualification_path)
    assert build['state'] == qualification['state'] == 'PASS', 'candidate build or qualification incomplete'
    source_sha = digest(SOURCE_MANIFEST)
    for report in (qualification, build):
        assert report['source_manifest'] == str(SOURCE_MANIFEST)
        assert report['source_manifest_sha256'] == source_sha, 'source differs from qualified/built source'
        assert report['steps'] and all(step['returncode'] == 0 for step in report['steps'])
    assert build['qualification'] == str(qualification_path)
    assert build['qualification_sha256'] == digest(qualification_path), 'qualification report changed after build'
    assert build['binaries'][str(BINARY)] == digest(BINARY), 'frozen candidate binary changed'
    manifest = read(SOURCE_MANIFEST)
    previous = read(R / 'source-v32-manifest.json')
    assert manifest['source'] == str(W) and manifest['snapshot'] == str(R / 'source-v35')
    assert manifest['parent_manifest'] == str(R / 'source-v32-manifest.json')
    before = {name: sha for name, sha in previous['files'].items() if engine_file(name)}
    after = {name: sha for name, sha in manifest['files'].items() if engine_file(name)}
    assert set(before) == set(after), 'source file inventory changed'
    assert {name for name in before if before[name] != after[name]} == CHANGED, 'unapproved engine delta'
    assert set(manifest['candidate_changes']) == CHANGED
    for name, sha in manifest['files'].items():
        assert digest(Path(manifest['snapshot']) / name) == sha, 'frozen source changed: ' + name
        if engine_file(name):
            assert digest(W / name) == sha, 'working engine differs from qualified candidate: ' + name
    return {
        str(SOURCE_MANIFEST): source_sha,
        str(build_path): digest(build_path),
        str(qualification_path): digest(qualification_path),
        str(BINARY): digest(BINARY),
    }


def verify_references():
    verify_staging()
    binding = read(S / 'candidate-binding.json')
    assert binding['state'] == 'QUALIFIED_AND_BOUND'
    assert binding['staging_manifest_sha256'] == digest(S / 'manifest.json')
    assert binding['sha256'] == verify_candidate_reports(), 'candidate changed after sealing'


def require_gone(identity):
    path = Path('/proc') / str(identity['native_pid']) / 'stat'
    assert not path.exists() or int(path.read_text().rsplit(')', 1)[1].split()[19]) != identity['native_start_ticks'], \
        'recorded predecessor process remains active'


def verify_completed_lifecycle(packet, unit):
    plan = read(packet / 'plan.json')
    result = read(packet / 'run-status.json')
    assert result['state'] == result['permission_restore'] == 'PASS'
    assert result['unit'] == unit
    assert subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value'], text=True).strip() == '0'
    assert subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', 'ActiveState', '--value'], text=True).strip() in ('inactive', 'failed')
    for prefix in ('', 'reopen-'):
        require_gone(read(packet / (prefix + 'native-identity.json')))
        assert read(packet / (prefix + 'native-result.json'))['returncode'] == 0
    summary = read(packet / 'summary.json')
    assert summary['state'] == summary['reopen'] == 'PASS'
    assert summary['exit_status'] == 0 and not summary['errors']
    assert summary['retained_files_unchanged'] is True
    assert summary['retained_allocated_bytes'] == 184707710976
    assert summary['sharing_validation']['state'] == 'PASS'
    assert summary['effective_configuration'] == plan['expected_configuration']
    assert summary['phases']['load']['operations'] == plan['records']
    assert summary['phases']['run']['operations'] == plan['operations']
    archive = read(packet / 'archive.json')
    assert archive['state'] == 'VERIFIED' and digest(archive['archive']) == archive['sha256']
    assert archive['packet'] == str(packet)
    deletion = read(packet / 'deletion.json')
    assert deletion['state'] == 'PASS' and deletion['other_files_unchanged'] is True
    assert deletion['namespace'] == plan['namespace'] and deletion['archive'] == archive


def validate_predecessor():
    verify_completed_lifecycle(B / 'a5b', 'axiom-ycsb-eval-static-a5b-pipeline-profile-v32-full5b.service')
    assert read(B / 'series-status.json')['state'] in ('PAUSED', 'PASS')
    unit = 'axiom-ycsb-eval-static-e5b-pipeline-both-2x-v34.service'
    verify_completed_lifecycle(PREVIOUS, unit)
    identity = read(PREVIOUS / 'execution-identity.json')
    assert identity['unit'] == unit
    assert identity['controller_pid'] == read(PREVIOUS / 'run-status.json')['controller_pid']
    require_gone({'native_pid': identity['controller_pid'], 'native_start_ticks': identity['controller_start_ticks']})
    final = read(PREVIOUS.parent / 'final-status.json')
    assert final['e_lifecycle'] == 'PASS' and final['e_unit_inactive'] is True
    assert final['controller_native_reopen_identities'] == 'GONE'
    assert final['state'] == 'E_REJECTED_PERFORMANCE_TX_NOT_RUN' and final['tx'] == 'NOT_SELECTED'
    # That E result rejected the old 2x settings; it does not reject this new 1x A candidate.
    current = os.stat('/dev/nvme2n1')
    assert (current.st_uid, current.st_gid, stat.S_IMODE(current.st_mode)) == (0, 6, 0o660)


def validate_arm_predecessor(name):
    assert name == 'a5b'
    selection = read(S / 'execution-selection.json')
    assert selection['state'] == 'READY', 'root has not selected this candidate for execution'
    assert selection['candidate_binding_sha256'] == digest(S / 'candidate-binding.json')
    assert selection['staging_manifest_sha256'] == digest(S / 'manifest.json')
    assert selection['parent_sequence_paused_or_finished'] is True
    validate_predecessor()


def validate_initial_catalog(catalog):
    retained = read(PREVIOUS / 'catalog-before.json')
    assert len(retained['nodes']) == len(catalog['nodes']) == 5905
    assert retained['allocated_bytes'] == catalog['allocated_bytes'] == 184707710976
    # The live parser represents each allocation as a tuple; saved JSON uses
    # lists. Round-trip only the representation, retaining every node field,
    # exact integer, allocation mask, and allocation position.
    serialized_nodes = json.loads(json.dumps(catalog['nodes']))
    assert serialized_nodes == retained['nodes'], 'retained catalog changed before candidate'


if __name__ == '__main__':
    verify_staging()
    print('PASS: exact original 1x A plan and staged tooling; no build, qualification, or launch claimed.')
