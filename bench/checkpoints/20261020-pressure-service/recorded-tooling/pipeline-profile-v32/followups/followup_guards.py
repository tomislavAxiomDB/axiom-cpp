"""Exact inherited plans and explicit predecessor gates; never starts work."""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess

P = Path(__file__).resolve().parent
R = P.parent.parent
W = Path('/home/ubuntu/axiom-pressure-service')
A = R / 'ycsb-pipeline-profile-v32/a5b'
E = P / 'e5b'
TX = P / 'tx'
OUT = Path('/mnt/ebs-archive/axiom-pipeline-profile-v32-bin')


def read(path):
    return json.loads(Path(path).read_text())


def digest(path):
    value = hashlib.sha256()
    with Path(path).open('rb') as source:
        for block in iter(lambda: source.read(1024 * 1024), b''):
            value.update(block)
    return value.hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_reference(path):
    expected = read(P / 'derivation-inputs.json')['sha256'][str(path)]
    require(digest(path) == expected, 'inherited evidence changed: ' + str(path))


def validate_plan(name='e5b'):
    require(name == 'e5b', 'this staged packet permits only workload E')
    plan = read(E / 'plan.json')
    baseline = Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs/E')
    original = shlex.split((baseline / 'command.txt').read_text())
    expected = list(original)
    expected[0] = str(OUT / 'ycsb')
    expected[expected.index('-P') + 1] = str(E / 'workload.properties')
    changes = {'axiom.dbpath': str(E / 'logical-db'),
               'axiom.routing_samples_path': str(E / 'routing-samples.tsv'),
               'axiom.memory_samples_path': str(E / 'memory-samples.tsv'),
               'axiom.trlmap_governor_fpr': '0.05'}
    expected = [arg.split('=', 1)[0] + '=' + changes[arg.split('=', 1)[0]]
                if '=' in arg and arg.split('=', 1)[0] in changes else arg for arg in expected]
    namespace = 'axiom-ycsb-e5b-pipeline-profile-v32.20261023'
    expected += ['-p', 'axiom.storage_namespace=' + namespace]
    require(plan['argv'] == expected, 'E command differs from exact September command and authorized differences')
    require(plan['packet'] == str(E) and plan['namespace'] == namespace, 'E path/namespace drift')
    require(plan['control_packet'] == str(baseline), 'E comparison reference drift')
    require(digest(baseline / 'command.txt') == plan['september_command_sha256'], 'E September command changed')
    require(digest(baseline / 'environment.txt') == plan['september_environment_sha256'], 'E September environment changed')
    environment = dict(line.split('=', 1) for line in (baseline / 'environment.txt').read_text().splitlines() if '=' in line)
    environment.update(AXIOM_IO_SCHED_MODE='pressure', AXIOM_IO_PRESSURE_FLUSH_EXEMPT='1')
    require(plan['environment'] == environment, 'E environment drift')
    config = next(line.strip() for line in (baseline / 'run.log').open() if line.startswith('AXIOM_CONFIG '))
    config = config.replace('trl_governor_fpr=0.025 ', 'trl_governor_fpr=0.05 ', 1)
    require(plan['expected_configuration'] == config, 'E effective configuration drift')
    require(plan['records'] == 5_000_000_000 and plan['operations'] == 200_000_000 and
            plan['wal'] == 'off' and plan['workload'] == 'E', 'E scale/workload/durability drift')
    original_properties = Path(original[original.index('-P') + 1])
    require(digest(original_properties) == digest(E / 'workload.properties') == plan['properties_sha256'],
            'E shared workload properties changed')
    inherited = R / 'ycsb-geometric-size-v24/e5b/plan.json'
    check_reference(inherited)
    require(plan['headroom'] == read(inherited)['headroom'], 'E inherited headroom check changed')
    return plan


def validate_tx_plan():
    original_packet = R / 'relational-durable-v23'
    check_reference(original_packet / 'plan.json')
    original = read(original_packet / 'plan.json')
    plan = read(TX / 'plan.json')
    expected = [arg.replace(str(original_packet), str(TX)) for arg in original['argv']]
    expected[0] = str(OUT / 'axiom-relational-mixed')
    expected[expected.index('--db') + 1] = expected[expected.index('--db') + 1].replace(
        'axiom-durable-tx-v23.20261022', 'axiom-durable-tx-v32.20261023')
    require(plan['argv'] == expected, 'TX command drift from original synchronous v23 workload')
    require(plan['environment'] == original['environment'], 'TX environment drift')
    for name in ('snapshot_production_profile.json', 'relational_mixed_profile.json'):
        check_reference(original_packet / name)
        require((TX / name).read_bytes() == (original_packet / name).read_bytes(), 'TX profile drift: ' + name)
    require(plan['argv'][plan['argv'].index('--durability') + 1] == 'sync', 'TX durability drift')
    return plan


def verify_sources():
    manifest_path = R / 'source-v32-manifest.json'
    check_reference(manifest_path)
    manifest = read(manifest_path)
    for name, sha in manifest['files'].items():
        require(digest(Path(manifest['snapshot']) / name) == sha, 'frozen source changed: ' + name)
        if name.startswith(('src/', 'include/', 'bench/workloads/', 'third_party/YCSB-cpp/')):
            require(digest(W / name) == sha, 'working source differs from qualified v32: ' + name)
    require(read(P.parent / 'qualification-status.json')['state'] == 'PASS', 'v32 qualification incomplete')
    return manifest


def require_gone(identity):
    path = Path('/proc') / str(identity['native_pid']) / 'stat'
    require(not path.exists() or int(path.read_text().rsplit(')', 1)[1].split()[19]) != identity['native_start_ticks'],
            'predecessor native/reopen process remains active')


def completed_ycsb(packet, expected_identity=None):
    state = read(packet / 'run-status.json')
    require(state['state'] == 'PASS' and state['permission_restore'] == 'PASS', 'predecessor is not complete PASS')
    require(read(packet / 'acceptance.json')['state'] == 'ACCEPTED', 'predecessor performance has not been accepted')
    if expected_identity is not None:
        require(all(state.get(key) == value for key, value in expected_identity.items()), 'predecessor launch identity changed')
    require(subprocess.check_output(['systemctl', '--user', 'show', state['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0',
            'predecessor service remains active')
    for prefix in ('', 'reopen-'):
        require_gone(read(packet / (prefix + 'native-identity.json')))
        require(read(packet / (prefix + 'native-result.json'))['returncode'] == 0, 'predecessor native/reopen failed')
    archive = read(packet / 'archive.json')
    require(archive['state'] == 'VERIFIED' and digest(archive['archive']) == archive['sha256'], 'predecessor archive is unverified')
    deletion = read(packet / 'deletion.json')
    require(deletion['state'] == 'PASS' and deletion['other_files_unchanged'] is True, 'predecessor namespace not safely retired')
    summary = read(packet / 'summary.json')
    require(summary['state'] == 'PASS' and summary['reopen'] == 'PASS' and summary['retained_files_unchanged'] is True,
            'predecessor correctness/reopen/retained-root check failed')


def validate_predecessor():
    inputs = read(P / 'derivation-inputs.json')
    require(digest(A / 'plan.json') == inputs['active_A_plan_sha256'], 'original candidate A plan changed')
    require(read(A / 'native-identity.json') == inputs['A_native'], 'candidate A native identity changed')
    completed_ycsb(A, inputs['A_identity'])


def validate_tx_predecessors():
    validate_predecessor()
    completed_ycsb(E)
    require(read(E / 'run-status.json')['unit'] == 'axiom-ycsb-eval-static-e5b-pipeline-profile-v32.service',
            'E service identity differs from staged runner')


if __name__ == '__main__':
    validate_plan()
    validate_tx_plan()
    print('PASS: exact inherited E and original synchronous TX plans; no launch or predecessor acceptance implied.')
