#!/usr/bin/env python3
"""Execute one frozen graph or relational comparison, without replacing a pool.

Run only the authorized engines; --axiom-only never launches a control.
--reuse-axiom binds completed candidate evidence and executes only RocksDB.
--check-ready verifies the packet and reports capacity without opening a DB.
The existing engine profile, service policy and 400-GiB headroom gate apply.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys

from snapshot_profile import PROFILE, PROFILE_PATH, check_service, environment, preflight


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def utc():
    # The existing guarded stop script requires whole-second UTC with Z.
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def save(path, value):
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def output(*command):
    return subprocess.check_output(command, text=True).strip()


def identity_idle(spec):
    raw = spec['retained_pool']['device']
    require(raw == PROFILE['engines']['axiom']['storage_path'], 'raw device/profile mismatch')
    require(Path(raw).resolve() == Path(raw) and not Path(raw).is_symlink(), 'raw path changed')
    require(output('lsblk', '-dn', '-o', 'SERIAL', raw) == spec['retained_pool']['serial'], 'device serial changed')
    require(output('lsblk', '-bdn', '-o', 'SIZE', raw) == str(spec['retained_pool']['physical_bytes']), 'device capacity changed')
    require(output('lsblk', '-nr', '-o', 'NAME', raw) == Path(raw).name, 'partitioned raw device')
    for command in (['findmnt', '-rn', '-S', raw], ['sudo', '-n', 'fuser', raw],
                    ['pgrep', '-f', '(^|/)(ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|axiom-snapshot-reads|axiom-snapshot-namespace-reads|rocksdb-snapshot-reads|axiom-graph|rocksdb-graph|axiom-relational|rocksdb-relational|axiom-relational-mixed|rocksdb-relational-mixed)( |$)']):
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        require(result.returncode == 1, 'storage busy or idle check unavailable: ' + ' '.join(command))
    block = Path('/sys/class/block') / Path(raw).name
    require(not any((block / 'holders').iterdir()), 'raw device has holders')
    require((block / 'inflight').read_text().split() == ['0', '0'], 'raw I/O in flight')


def verify_packet(root):
    manifest = json.loads((root / 'manifest.json').read_text())
    require(manifest['qualification']['state'] == 'PASS', 'qualification incomplete')
    for name, expected in manifest['files'].items():
        path = root / name
        require(path.resolve().is_relative_to(root) and path.is_file() and digest(path) == expected,
                'frozen packet changed: ' + name)
    for name, expected in manifest['dynamic_libraries'].items():
        require(digest(Path(name)) == expected, 'linked library changed: ' + name)
    require((root / PROFILE_PATH.name).read_bytes() == PROFILE_PATH.read_bytes(), 'profile differs from recorded settings')
    spec = json.loads((root / 'experiment.json').read_text())
    require(spec['workload'] in ('graph', 'relational', 'relational-mixed'), 'unsupported workload')
    require(spec['retained_pool']['capacity_bytes'] == PROFILE['raw_capacity_bytes'], 'pool capacity drift')
    configs = {}
    for engine in ('axiom', 'rocksdb'):
        command = spec['commands'][engine]
        require(command[0] == str(root / f'{engine}-{spec["workload"]}'), 'binary path not bound to packet')
        require(len(command[1:]) % 2 == 0, 'malformed native options')
        args = dict(zip(command[1::2], command[2::2]))
        require(len(args) * 2 == len(command[1:]), 'duplicate native option')
        require(args.get('--profile-lock') == str(root / PROFILE_PATH.name), 'profile path not frozen')
        if spec['workload'] == 'relational-mixed':
            require(args.get('--mixed-profile') == str(root / 'relational_mixed_profile.json'),
                    'mixed profile path not frozen')
        path = Path(args['--db'])
        if engine == 'axiom':
            require(path.parent == Path(spec['retained_pool']['logical_root']) and
                    path.name == root.name + '-' + spec['workload'], 'DB must use its own child namespace')
        else:
            require(path == root / 'rocksdb/db', 'RocksDB must use its own packet directory')
        config = preflight(command, engine, environment(engine))
        expected = json.loads((root / f'{engine}-expected-config.json').read_text())
        require(config == expected, 'native workload or configuration changed')
        if spec['workload'] == 'relational-mixed':
            require(config.get('mixed_profile') == json.loads((root / 'relational_mixed_profile.json').read_text()),
                    'mixed protocol differs from frozen profile')
        configs[engine] = config
    return spec, configs


def capacity(root):
    free = shutil.disk_usage(root).free
    return {'free_bytes': free, 'required_bytes': 400 << 30, 'ready': free >= (400 << 30)}


def raw_capacity(root, spec):
    """Admission check only; it never changes pool or engine configuration."""
    demand = spec.get('raw_headroom')
    if demand is None:
        require(spec['workload'] != 'relational-mixed', 'mixed raw headroom evidence missing')
        return None
    require(isinstance(demand['required_bytes'], int) and demand['required_bytes'] > 0 and demand['basis'],
            'invalid raw headroom estimate')
    pool = spec['retained_pool']
    raw = json.loads(subprocess.check_output(['sudo', '-n', sys.executable,
        str(root / 'read_pool_headroom.py'), pool['device'], str(pool['physical_bytes']),
        str(pool['capacity_bytes'])], text=True))
    return {'ready': raw['free_bytes'] >= demand['required_bytes'], 'raw': raw,
            'required_bytes': demand['required_bytes'], 'basis': demand['basis']}


def prepare_filesystem_parent(root):
    parent = root / 'rocksdb'
    require(not parent.is_symlink(), 'RocksDB parent must not be a symlink')
    require(not (parent / 'db').exists(), 'RocksDB database already exists')
    parent.mkdir(exist_ok=True)


def retained_native(baseline, spec, configs, native_engine):
    """Bind completed equivalent native evidence; never launch it again."""
    prior_spec, prior_configs = verify_packet(baseline)
    require(prior_spec['workload'] == spec['workload'], 'baseline workload differs')
    # verify_packet already binds each namespace to its new packet's private
    # child. This identity must differ; every actual engine setting must match.
    def settings(configurations):
        return {engine: {key: value for key, value in config.items()
                         if not (engine == 'axiom' and key == 'storage_namespace')}
                for engine, config in configurations.items()}
    require(settings(prior_configs) == settings(configs), 'baseline effective configuration differs')
    for engine in ('axiom', 'rocksdb'):
        def parameters(command):
            return {k: v for k, v in zip(command[1::2], command[2::2])
                    if k not in ('--db', '--profile-lock', '--mixed-profile')}
        require(parameters(prior_spec['commands'][engine]) == parameters(spec['commands'][engine]),
                'baseline workload parameters differ')
    receipt = baseline / 'comparison.json'
    state = json.loads(receipt.read_text())
    output_name = native_engine + '.jsonl'
    if state['state'] != 'PASS' and native_engine == 'rocksdb':
        receipt = baseline / 'comparison-resumed.json'
        state = json.loads(receipt.read_text())
        require(state['prior_comparison_sha256'] == digest(baseline / 'comparison.json'),
                'baseline continuation receipt changed')
        output_name = 'rocksdb-resumed.jsonl'
    require(state['state'] == 'PASS', 'baseline comparison did not pass')
    data = baseline / output_name
    validator = __import__('validate_' + spec['workload'].replace('-', '_')).validate
    validated = validator(data)
    require(validated['status'] == 'PASS', 'baseline native validation failed')
    return {'packet': str(baseline), 'receipt': str(receipt), 'receipt_sha256': digest(receipt),
            'output': str(data), 'output_sha256': digest(data), 'validation': validated,
            'rerun': False}


def retained_rocksdb(baseline, spec, configs):
    return retained_native(baseline, spec, configs, 'rocksdb')


def retained_axiom(baseline, spec, configs):
    return retained_native(baseline, spec, configs, 'axiom')


def main(*, packet_verifier=None, control_verifier=None, result_validator=None,
         capacity_verifier=None, require_retained_control=False):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--unit')
    parser.add_argument('--check-ready', action='store_true')
    execution = parser.add_mutually_exclusive_group()
    execution.add_argument('--reuse-rocksdb', type=Path,
                        help='Completed equivalent comparison; execute only the Axiom candidate')
    execution.add_argument('--reuse-axiom', type=Path,
                           help='Completed equivalent Axiom candidate; execute only fresh RocksDB')
    execution.add_argument('--axiom-only', action='store_true',
                           help='Execute only Axiom; do not assert control equivalence')
    args = parser.parse_args()
    require(not require_retained_control or args.reuse_rocksdb is not None or args.axiom_only,
            'this workload requires a retained control; no new control is authorized')
    verify = packet_verifier or verify_packet
    control = control_verifier or retained_rocksdb
    check_capacity = capacity_verifier or capacity
    root = args.packet.resolve()
    spec, configs = verify(root)
    reference = control(args.reuse_rocksdb.resolve(), spec, configs) if args.reuse_rocksdb else None
    candidate = retained_axiom(args.reuse_axiom.resolve(), spec, configs) if args.reuse_axiom else None
    engines = ('rocksdb',) if candidate else ('axiom',) if reference or args.axiom_only else ('axiom', 'rocksdb')
    mode = ('retained-axiom' if candidate else 'axiom-only' if args.axiom_only else
            'retained-control' if reference else 'pair')
    if args.check_ready:
        print(json.dumps({'packet': str(root), 'qualification': 'PASS', 'workload': spec['workload'],
                          'capacity': check_capacity(root), 'database_opened': False,
                          'retained_rocksdb': reference, 'retained_axiom': candidate, 'execution_mode': mode,
                          'executed_engines': engines}, indent=2))
        return
    require(args.unit, 'a tracked systemd unit is required')
    require(not (root / 'comparison.json').exists(), 'comparison already attempted; no automatic retry')
    state = {'state': 'RUNNING', 'unit': args.unit, 'service_pid': os.getpid(),
             'started_utc': utc(), 'workload': spec['workload'], 'steps': [],
             'execution_mode': mode, 'executed_engines': engines,
             'pool_reformatted': False, 'retained_root_replaced': False}
    if reference:
        state['retained_rocksdb'] = reference
    if candidate:
        state['retained_axiom'] = candidate
    process, changed_permissions = None, False

    def tracked(status):
        (root / 'tracked-service.status').write_text(
            f'state={status}\nunit={args.unit}\nservice_scope=user\nstarted_utc={state["started_utc"]}\n'
            f'service_pid={os.getpid()}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        # The validated service uses KillMode=mixed: its initial signal goes
        # only to this runner. Drain the exact child we own before restoring
        # raw permissions, instead of waiting for its full workload deadline.
        if process is not None and process.poll() is None:
            process.send_signal(signum)
        raise InterruptedError(f'tracked comparison received signal {signum}')

    def run(name, command, env, json_output=False):
        nonlocal process
        step = {'name': name, 'command': command, 'started_utc': utc()}
        state['steps'].append(step); state['active_step'] = name
        with (root / (name + '.log')).open('x') as log, (root / (name + '.jsonl')).open('x') as data:
            process = subprocess.Popen(command, env=env, stdout=data if json_output else log, stderr=log)
            step.update(pid=process.pid, start_ticks=Path(f'/proc/{process.pid}/stat').read_text().rsplit(')', 1)[1].split()[19])
            save(root / 'comparison.json', state)
            step['returncode'] = process.wait(); step['finished_utc'] = utc()
        save(root / 'comparison.json', state)
        require(step['returncode'] == 0, name + ' failed; evidence retained')

    signal.signal(signal.SIGTERM, interrupted); signal.signal(signal.SIGINT, interrupted)
    raw = spec['retained_pool']['device']
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            check_service(args.unit)
            require(output('systemctl', '--user', 'show', args.unit, '-p', 'MainPID', '--value') == str(os.getpid()),
                    'this process is not the tracked unit main PID')
            identity_idle(spec)
            headroom = check_capacity(root)
            require(headroom['ready'], 'insufficient headroom: ' + json.dumps(headroom))
            raw_headroom = raw_capacity(root, spec) if 'axiom' in engines else None
            if raw_headroom is not None:
                save(root / 'raw-headroom.json', raw_headroom)
                require(raw_headroom['ready'], 'insufficient raw headroom: ' + json.dumps(raw_headroom))
            tracked('RUNNING'); save(root / 'comparison.json', state)
            if candidate:
                # Preserve native output verbatim; its original namespace and
                # timestamps remain bound to the retained receipt and hashes.
                require(digest(Path(candidate['output'])) == candidate['output_sha256'],
                        'retained Axiom output changed before copy')
                with Path(candidate['output']).open('rb') as data, (root / 'axiom.jsonl').open('xb') as copied:
                    shutil.copyfileobj(data, copied)
                save(root / 'axiom-validation.json', candidate['validation'])
            for engine in engines:
                identity_idle(spec)
                require(check_capacity(root)['ready'], 'insufficient headroom before ' + engine)
                if engine == 'axiom':
                    require(output('stat', '-c', '%U:%G %a', raw) == 'root:disk 660', 'original raw permissions changed')
                    subprocess.run(['sudo', '-n', 'chown', 'ubuntu:ubuntu', raw], check=True)
                    changed_permissions = True
                    subprocess.run(['sudo', '-n', 'chmod', '0600', raw], check=True)
                else:
                    prepare_filesystem_parent(root)
                    calibration = {**os.environ, **spec['filesystem_calibration'],
                                   'DEV_FILE': str(root / 'device-calibration.bin')}
                    run('calibration-before', ['bash', str(root / 'fiocal.sh'), 'semantic-before'], calibration)
                    require('SUSPECT' not in (root / 'calibration-before.log').read_text() and
                            'FIOCAL ' in (root / 'calibration-before.log').read_text(), 'pre-calibration invalid')
                run(engine, spec['commands'][engine], environment(engine), True)
                validator = result_validator or __import__('validate_' + spec['workload'].replace('-', '_')).validate
                result = validator(root / (engine + '.jsonl'))
                save(root / (engine + '-validation.json'), result)
                if engine == 'axiom':
                    identity_idle(spec)
                    subprocess.run(['sudo', '-n', 'chown', 'root:disk', raw], check=True)
                    subprocess.run(['sudo', '-n', 'chmod', '0660', raw], check=True)
                    require(output('stat', '-c', '%U:%G %a', raw) == 'root:disk 660', 'permission restoration')
                    changed_permissions = False; state['permission_restore'] = 'PASS'
                else:
                    run('calibration-after', ['bash', str(root / 'fiocal.sh'), 'semantic-after'], calibration)
                    require('SUSPECT' not in (root / 'calibration-after.log').read_text() and
                            'FIOCAL ' in (root / 'calibration-after.log').read_text(), 'post-calibration invalid')
            state['state'] = 'PASS'
        except BaseException as error:
            state.update(state='STOPPED' if isinstance(error, InterruptedError) else 'FAILED', failure=str(error))
            raise
        finally:
            # The signal handler forwards the guarded stop to our exact child.
            # Drain it before changing permissions; never kill a guessed PID.
            try:
                if process is not None and process.poll() is None:
                    process.wait()
                if changed_permissions:
                    identity_idle(spec)
                    subprocess.run(['sudo', '-n', 'chown', 'root:disk', raw], check=True)
                    subprocess.run(['sudo', '-n', 'chmod', '0660', raw], check=True)
                    require(output('stat', '-c', '%U:%G %a', raw) == 'root:disk 660', 'permission restoration')
                    state['permission_restore'] = 'PASS'
            except BaseException as error:
                state.update(state='FAILED', cleanup_failure=str(error))
                raise
            finally:
                state['finished_utc'] = utc(); save(root / 'comparison.json', state); tracked('EXITED')


if __name__ == '__main__':
    main()
