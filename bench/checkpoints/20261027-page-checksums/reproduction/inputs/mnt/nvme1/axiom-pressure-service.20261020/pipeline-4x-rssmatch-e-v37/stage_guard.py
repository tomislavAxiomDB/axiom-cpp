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
BINARY = Path('/mnt/ebs-archive/axiom-cache-dropless-v37-bin/ycsb')
V35 = R / 'handle-cost-v35'
V36 = R / 'load-underfeeding-v36'
C37 = R / 'cache-dropless-v37'
V34 = R / 'pipeline-both-2x-v34'
FACTOR = 4
BUDGET = 2550136832
SHARD = 47841280
NAME = 'pipeline-4x-rssmatch-e-v37'
FLOOR = 86195044352
P4 = R / 'pipeline-4x-v36'
PREVIOUS = V35 / 'followups/e5b'
LATEST = P4 / 'followups/e5b'
SOURCE_MANIFEST = R / 'source-v37-manifest.json'
ENGINE_CHANGES = {'include/flush_witness_coordinator.h', 'include/flush_range_writer.h',
                  'src/flush_range_writer.cpp', 'src/parallel_flush.cpp',
                  'include/flush_sort_executor.h', 'src/flush_sort_executor.cpp'}
TEST_CHANGES = {'tests/test_flush_witness_coordinator.cpp', 'tests/test_flush_range_writer.cpp',
                'tests/test_flush_executor_coordinator.cpp'}
CHANGED = {'include/page_cache.h', 'src/database.cpp'}
sys.dont_write_bytecode = True


def validate_plan(name):
    assert name == 'a5b', 'only representative A is staged'
    series = read(S / 'plan.json')
    assert series['order'] == ['a5b'] and series['automatic_advancement'] is False
    assert series['fresh_dataset_each_arm'] is True and series['parameter_changes'] == {'axiom.memtable_pipeline_budget_bytes': {'from': 637534208, 'to': BUDGET}, 'axiom.memtable_bytes': {'from': 11960320, 'to': SHARD}, 'axiom.page_cache_bytes': {'from': 65536, 'to': FLOOR}}
    assert series['records'] == 5000000000 and series['operations'] == {'A': 1000000000}
    assert series['wal'] == 'off' and series['binary'] == str(BINARY)
    assert series['comparison_control_packet'] == str(P4 / 'a5b')
    assert series['comparison_control_packets'] == [str(P4 / 'a5b'), str(V36 / 'a5b')]
    assert series['source_manifest'] == str(SOURCE_MANIFEST)
    assert series['qualification'] == str(C37 / 'qualification-status.json')
    assert series['benchmark_build'] == str(C37 / 'benchmark-build.json')
    assert series['predecessor'] == str(LATEST)
    base_path = B / name / 'plan.json'
    assert digest(base_path) == read(S / 'derivation-inputs.json')['sha256'][str(base_path)]
    base = read(base_path)
    packet = S / name
    plan = read(packet / 'plan.json')
    namespace = 'axiom-ycsb-a5b-' + NAME + '.20261026'
    replacements = {
        'axiom.dbpath': str(packet / 'logical-db'),
        'axiom.routing_samples_path': str(packet / 'routing-samples.tsv'),
        'axiom.memory_samples_path': str(packet / 'memory-samples.tsv'),
        'axiom.storage_namespace': namespace,
    }
    expected = [arg.partition('=')[0] + '=' + replacements[arg.partition('=')[0]]
                if arg.partition('=')[0] in replacements else arg for arg in base['argv']]
    expected[0] = str(BINARY)
    expected[expected.index('axiom.memtable_bytes=11960320')] = 'axiom.memtable_bytes=' + str(SHARD)
    expected[expected.index('axiom.memtable_pipeline_budget_bytes=637534208')] = 'axiom.memtable_pipeline_budget_bytes=' + str(BUDGET)
    expected[expected.index('axiom.page_cache_bytes=65536')] = 'axiom.page_cache_bytes=' + str(FLOOR)
    expected[expected.index('-P') + 1] = str(packet / 'workload.properties')
    assert plan['argv'] == expected, 'only the binary, isolated output paths, the two scaled memtable values and the cache floor may differ'
    assert plan['namespace'] == namespace and plan['packet'] == str(packet)
    allowed = {'argv', 'packet', 'namespace', 'authorization', 'candidate', 'derived_from', 'state', 'expected_configuration'}
    scaled = base['expected_configuration'].replace('memtable_bytes_per_shard=11960320 ', 'memtable_bytes_per_shard=' + str(SHARD) + ' ')
    scaled = scaled.replace('memtable_pipeline_budget_bytes=637534208 ', 'memtable_pipeline_budget_bytes=' + str(BUDGET) + ' ')
    assert plan['expected_configuration'] == scaled and scaled != base['expected_configuration']
    assert set(plan) == set(base)
    for key in set(base) - allowed:
        assert plan[key] == base[key], 'forbidden plan drift: ' + key
    assert plan['candidate'] == NAME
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
    build_path = C37 / 'benchmark-build.json'
    qualification_path = C37 / 'qualification-status.json'
    assert digest(S / 'benchmark-build.json') == digest(build_path), 'copied build report differs'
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
    previous = read(R / 'source-v36-manifest.json')
    assert manifest['source'] == str(W) and manifest['snapshot'] == str(R / 'source-v37')
    assert manifest['parent_manifest'] == str(R / 'source-v36-manifest.json')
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


def validate_cancelled_predecessor():
    unit = 'axiom-ycsb-eval-static-e5b-handle-cost-v35.service'
    namespace = 'axiom-ycsb-e5b-handle-cost-v35.20261023'
    stop = read(PREVIOUS / 'stop-request.json')
    consumed = read(PREVIOUS / 'stop-receipt.json')
    receipt = read(PREVIOUS / 'cancellation-final.json')
    result = read(PREVIOUS / 'run-status.json')
    assert stop['unit'] == unit and stop['request_utc'] == '2026-10-23T19:27:58Z'
    assert (stop['controller_pid'], stop['controller_start_ticks'], stop['native_pid'], stop['native_start_ticks']) == (2790087, 319370563, 2790136, 319371054)
    assert result['state'] == 'FAILED' and result['permission_restore'] == 'PASS'
    assert result['error'] == "InterruptedError('tracked service received signal 15')"
    assert result['unit'] == unit and result['controller_pid'] == stop['controller_pid']
    assert result['started_utc'] < stop['request_utc']
    assert consumed['state'] == 'STOPPED_INCOMPLETE' and consumed['consumed'] is True
    assert consumed['stop_helper_returncode'] == 0
    for key in ('unit', 'request_utc', 'controller_pid', 'controller_start_ticks', 'native_pid', 'native_start_ticks'):
        assert consumed[key] == stop[key]
    assert receipt['state'] == receipt['permission_restore'] == 'PASS'
    assert receipt['benchmark_state'] == 'STOPPED_INCOMPLETE' and receipt['namespace'] == namespace
    assert receipt['original_failed_status_preserved'] is True
    assert receipt['retained_entries'] == 5905 and receipt['retained_allocated_bytes'] == 184707710976
    assert receipt['controller_gone'] is True and receipt['native_gone'] is True
    require_gone({'native_pid': stop['controller_pid'], 'native_start_ticks': stop['controller_start_ticks']})
    require_gone({'native_pid': stop['native_pid'], 'native_start_ticks': stop['native_start_ticks']})
    assert subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value'], text=True).strip() == '0'
    assert subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', 'ActiveState', '--value'], text=True).strip() in ('inactive', 'failed')
    assert read(PREVIOUS / 'summary.json')['state'] == 'STOPPED_INCOMPLETE'
    archive = read(PREVIOUS / 'archive.json')
    assert archive == receipt['archive'] and archive['state'] == 'VERIFIED'
    assert archive['packet'] == str(PREVIOUS) and digest(archive['archive']) == archive['sha256']
    deletion = read(PREVIOUS / 'deletion.json')
    assert deletion == receipt['deletion'] and deletion['archive'] == archive
    assert deletion['state'] == 'PASS' and deletion['other_files_unchanged'] is True
    assert deletion['namespace'] == namespace
    # This is evidence that the old E is retired, never a stop instruction for v36.


def validate_predecessor():
    verify_completed_lifecycle(B / 'a5b', 'axiom-ycsb-eval-static-a5b-pipeline-profile-v32-full5b.service')
    verify_completed_lifecycle(V35 / 'a5b', 'axiom-ycsb-eval-static-a5b-handle-cost-v35.service')
    assert read(B / 'series-status.json')['state'] in ('PAUSED', 'PASS')
    validate_cancelled_predecessor()
    verify_completed_lifecycle(V36 / 'a5b', 'axiom-ycsb-eval-static-a5b-load-underfeeding-v36.service')
    verify_completed_lifecycle(V36 / 'followups/e5b', 'axiom-ycsb-eval-static-e5b-load-underfeeding-v36.service')
    verify_completed_lifecycle(P4 / 'a5b', 'axiom-ycsb-eval-static-a5b-pipeline-4x-v36.service')
    verify_completed_lifecycle(LATEST, 'axiom-ycsb-eval-static-e5b-pipeline-4x-v36.service')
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
    retained = read(LATEST / 'catalog-before.json')
    assert len(retained['nodes']) == len(catalog['nodes']) == 5905
    assert retained['allocated_bytes'] == catalog['allocated_bytes'] == 184707710976
    # The live parser represents each allocation as a tuple; saved JSON uses
    # lists. Round-trip only the representation, retaining every node field,
    # exact integer, allocation mask, and allocation position.
    serialized_nodes = json.loads(json.dumps(catalog['nodes']))
    assert serialized_nodes == retained['nodes'], 'retained catalog changed before candidate'


if __name__ == '__main__':
    verify_staging()
    print('PASS: v37 A plan with both memtable settings x' + str(FACTOR) + ' and cache floor ' + str(FLOOR) + '; staged tooling verified.')
