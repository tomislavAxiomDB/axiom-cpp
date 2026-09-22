#!/usr/bin/env python3
"""Frozen, detached Bf-Tree gate or actual common-harness pilot.

Each invocation owns a new root result directory, private NVMe directory and
exact system service. Never reuses a database, stop receipt, or partial result.
"""
import argparse
import fcntl
import hashlib
import json
import os
import pathlib
import re
import resource
import shlex
import shutil
import subprocess
import tempfile
import time

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BUILD = pathlib.Path('/mnt/nvme1/axiom-bftree-build.jFlyw8dI')
LOCK = pathlib.Path('/mnt/nvme1/.axiom-benchmark.lock')


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def stamp():
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def ticks(pid):
    return pathlib.Path('/proc', str(pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]


def new(path, text):
    with path.open('x') as stream:
        stream.write(text)


def put_json(path, value):
    new(path, json.dumps(value, indent=2) + '\n')


def status(root, **values):
    with (root / 'tracked-service.status').open('a') as stream:
        stream.write(''.join(f'{key}={value}\n' for key, value in values.items()))


def prepare(kind, gate, clients=96, wal_segment=32768, wal_flush_us=10, timer_slack_ns=50000,
            wal_backend='Std', min_record=4, max_record=2048, page_bytes=16384, data_backend='StdDirect',
            diagnostic_pair_bytes=None, wal_enabled=True, preallocate_bytes=0, gate_buffer_bytes=33554432):
    require(kind in ('gate', 'trial', 'pilot', 'screen', 'tuning'), 'unsupported run kind')
    require(type(gate_buffer_bytes) is int and gate_buffer_bytes in (3145728, 33554432, 50331648),
            'unsupported correctness-gate buffer')
    require(kind == 'gate' or gate_buffer_bytes == 33554432, 'gate buffer is only for correctness tests')
    require(clients in (8, 16, 32, 64, 96), 'unsupported explicit client count')
    require(wal_segment in (4096, 8192, 16384, 32768, 65536), 'unsupported WAL segment')
    require(wal_flush_us in (0, 1, 10, 50, 100), 'unsupported WAL interval')
    require(timer_slack_ns in (1, 50000), 'unsupported timer slack')
    require(wal_backend in ('Std', 'StdDirect'), 'unsupported WAL backend')
    require(type(wal_enabled) is bool, 'WAL enabled must be boolean')
    require(wal_enabled or wal_backend == 'Std', 'WAL-off uses canonical unused Std backend')
    require(data_backend in ('StdDirect', 'IoUringBlocking', 'IoUringPolling'), 'unsupported direct data backend')
    if data_backend == 'IoUringPolling':
        require(pathlib.Path('/sys/block/nvme1n1/queue/io_poll').read_text().strip() == '1',
                'native polling backend requires configured NVMe polling queues; no implicit host change')
    require(page_bytes in (16384, 32768), 'unsupported native page size')
    require(type(preallocate_bytes) is int and (preallocate_bytes == 0 or
            4096 + page_bytes <= preallocate_bytes < 2**63 and preallocate_bytes % 4096 == 0),
            'invalid data preallocation size')
    if kind == 'gate':
        require(preallocate_bytes in (0, 512 * 1024**2), 'gate reservation must be512MiB or disabled')
    require(diagnostic_pair_bytes in (None, 32), 'unsupported record-size diagnostic')
    require(diagnostic_pair_bytes is None or kind in ('gate', 'screen'), 'diagnostic must be a gate/screen')
    pair_bytes = diagnostic_pair_bytes or 142
    require(page_bytes // 4096 <= min_record <= pair_bytes and 142 <= max_record <= 2048,
            'unsupported record-size bounds')
    records, transactions = {'gate': (1000000, 0), 'trial': (20000000, 5000000),
                             'pilot': (100000000, 10000000),
                             'screen': (200000000, 20000000),
                             'tuning': (500000000, 50000000)}[kind]
    if kind == 'gate' and diagnostic_pair_bytes is not None:
        records = 2000000  # Keep the small-record correctness fixture beyond its32MiB buffer.
    final_snapshot = kind not in ('screen', 'tuning')
    ycsb_sha256 = digest(BUILD / 'cpp-build/frozen-harness/ycsb')
    require(shutil.disk_usage('/home/ubuntu').free > 1024**3, 'root artifact headroom')
    if kind != 'gate':
        require(gate is not None, 'completed gate root required')
        accepted = json.loads((gate / 'summary.json').read_text())
        require(accepted['kind'] == 'gate' and accepted['validation'] == 'PASS', 'gate not passed')
        gate_spec = json.loads((gate / 'spec.json').read_text())
        require(gate_spec.get('wal_enabled', True) == wal_enabled, 'WAL policy was not gated')
        require(bool(gate_spec.get('preallocate_bytes', 0)) == bool(preallocate_bytes),
                'preallocation policy was not gated')
        require(gate_spec.get('diagnostic_pair_bytes') == diagnostic_pair_bytes,
                'record-size profile was not gated')
        require(gate_spec.get('wal_backend', 'StdDirect') == wal_backend, 'WAL backend was not gated')
        require(gate_spec.get('data_backend', 'StdDirect') == data_backend, 'data backend was not gated')
        require(gate_spec.get('min_record_bytes', 4) == min_record and
                gate_spec.get('max_record_bytes', 2048) == max_record and
                gate_spec.get('page_bytes', 16384) == page_bytes, 'page/record geometry was not gated')
        require(gate_spec.get('build_ycsb_sha256') == ycsb_sha256, 'binary does not match gated build')
        subprocess.run(['sha256sum', '--check', '--quiet', 'completed-results.sha256'],
                       cwd=gate, check=True)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-bftree-' + kind + '.20260921.', dir='/home/ubuntu'))
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-bftree-' + kind + '.', dir='/mnt/nvme1'))
    unit = 'axiom-ycsb-native-calibration-bftree-' + kind + '-' + root.name.split('.')[-1].lower() + '.service'
    shutil.copy2(__file__, root / 'run_bftree.py')
    shutil.copy2(REPO / 'bench/sample_process_system_io.sh', root / 'sample_process_system_io.sh')
    shutil.copy2(REPO / 'bench/stop_tracked_ycsb_run.sh', root / 'stop_tracked_ycsb_run.sh')
    if kind in ('screen', 'tuning'):
        for name in ('guard_bftree.py', 'progress.py', 'validate_bftree.py'):
            shutil.copy2(REPO / 'bench/checkpoints/20260921-bftree' / name, root / name)
    if kind != 'gate':
        shutil.copy2(REPO / 'bench/checkpoints/20260921-bftree/sample_bftree_memory.py', root / 'sample_bftree_memory.py')
        shutil.copy2(REPO / 'bench/checkpoints/20260921-bftree/inspect_bftree_io.py', root / 'inspect_bftree_io.py')
        shutil.copy2(REPO / 'bench/checkpoints/20260920-wiredtiger-leanstore/inspect_native_io.py',
                     root / 'inspect_native_io.py')
    binary_source = BUILD / 'cpp-build' / ('test_bftree_runtime' if kind == 'gate' else 'frozen-harness/ycsb')
    binary = root / binary_source.name
    shutil.copy2(binary_source, binary)
    subprocess.run(['tar', '-czf', str(root / 'adapter-source.tar.gz'), '-C', str(REPO),
                    'third_party/YCSB-cpp/bftree', 'bench/checkpoints/20260921-bftree'], check=True)
    database = scratch / 'database'
    if kind == 'gate':
        require((clients, wal_segment, wal_flush_us) == (96, 32768, 10), 'gate uses its fixed stress geometry')
        diagnostic_args = [str(diagnostic_pair_bytes or 142), str(wal_enabled).lower(),
                           str(preallocate_bytes), str(gate_buffer_bytes)]
        steps = [dict(label=mode, argv=[str(binary), mode, str(database), str(records), wal_backend,
                                     str(min_record), str(max_record), str(page_bytes), data_backend] + diagnostic_args,
                      marker='BFTREE_GATE ' + ('fresh_crud_scan_snapshot=PASS' if mode == 'create'
                                               else 'snapshot_reopen=PASS'))
                 for mode in ('create', 'recover')]
        steps.append(dict(label='create_no_snapshot',
            argv=[str(binary), 'create_no_snapshot', str(scratch / 'database_no_snapshot'),
                  str(records), wal_backend, str(min_record), str(max_record), str(page_bytes), data_backend] + diagnostic_args,
                  marker='BFTREE_GATE fresh_crud_scan_no_snapshot=PASS'))
    else:
        props = dict(recordcount=records, operationcount=transactions, workload='core',
                     loadthreadcount=clients, runthreadcount=clients, readallfields='true',
                     writeallfields='true', requestdistribution='zipfian', insertorder='hashed',
                     keyencoding='uint64be', fieldcount=1,
                     fieldlength=10 if diagnostic_pair_bytes is not None else 120, field_len_dist='constant',
                     status='true', measurementtype='hdrhistogram', minscanlength=1,
                     maxscanlength=100, scanlengthdistribution='uniform', readproportion=.5,
                     updateproportion=.5, insertproportion=0, scanproportion=0, readmodifywriteproportion=0)
        props.update({'status.interval': 10, 'bftree.path': str(database),
                      'bftree.buffer_bytes': 4294967296, 'bftree.page_bytes': page_bytes,
                      'bftree.wal_segment_bytes': wal_segment, 'bftree.wal_flush_us': wal_flush_us,
                      'bftree.wal_backend': wal_backend,
                      'bftree.wal_enabled': str(wal_enabled).lower(),
                      'bftree.preallocate_bytes': preallocate_bytes,
                      'bftree.data_backend': data_backend,
                      'bftree.min_record_bytes': min_record, 'bftree.max_record_bytes': max_record,
                      'bftree.snapshot_on_close': str(final_snapshot).lower()})
        if diagnostic_pair_bytes is not None:
            props['bftree.diagnostic_pair_bytes'] = diagnostic_pair_bytes
        argv = [str(binary), '-load', '-run', '-db', 'bftree']
        for key, value in props.items():
            argv += ['-p', str(key) + '=' + str(value)]
        steps = [dict(label='run', argv=argv, marker='BFTREE_STATS ')]
        put_json(root / 'accepted-gate.json', dict(root=str(gate), result_sha256=digest(gate / 'summary.json')))
    spec = dict(kind=kind, unit=unit, database=str(database), steps=steps,
                timeout_seconds=300 if kind == 'gate' else (10800 if kind == 'tuning' else
                                                          3600 if kind == 'screen' else 1800),
                records=records, transactions=transactions, clients=clients,
                wal_segment_bytes=wal_segment, wal_flush_us=wal_flush_us,
                wal_backend=wal_backend, wal_enabled=wal_enabled,
                preallocate_bytes=preallocate_bytes,
                data_backend=data_backend, build_ycsb_sha256=ycsb_sha256,
                snapshot_on_close=final_snapshot, snapshot_support=final_snapshot,
                min_record_bytes=min_record, max_record_bytes=max_record, page_bytes=page_bytes,
                rss_limit_bytes=int(7.3 * 1024**3),
                timer_slack_ns=timer_slack_ns,
                upstream_commit='ca6130715eeba872682747852b5da2cde32838aa',
                native_patches=['scan_clean_mini_base', 'thread_local_io_rings', 'aligned_buffer_capacity'],
                target_hwm_gib=7.3, buffer_bytes=gate_buffer_bytes if kind == 'gate' else 4294967296,
                durability=(('NO_WAL_DISPOSABLE_NO_CRASH_RECOVERY' if not final_snapshot else
                             'NO_WAL_CLEAN_SNAPSHOT_ONLY') if not wal_enabled else
                            'NATIVE_WAL_WAIT_FOR_BUFFERED_WRITE_NO_SNAPSHOT_SUPPORT_CRASH_REPLAY_INCOMPLETE'
                            if kind in ('screen', 'tuning') else
                            'NATIVE_WAL_WAIT_FOR_WRITE_CLEAN_SNAPSHOT_CRASH_REPLAY_INCOMPLETE'))
    if diagnostic_pair_bytes is not None:
        spec['diagnostic_pair_bytes'] = diagnostic_pair_bytes
    put_json(root / 'spec.json', spec)
    new(root / 'input.sha256', ''.join(digest(p) + '  ' + p.name + '\n'
        for p in sorted(root.iterdir()) if p.is_file()))
    command = ['sudo', '-n', 'systemd-run', '--unit=' + unit, '--uid=ubuntu', '--gid=ubuntu',
               '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
               '--property=LimitCORE=0', '--property=TasksMax=1024', '--property=TimeoutStopSec=15',
               '--property=TimerSlackNSec=' + str(timer_slack_ns) + 'ns',
               '--property=RuntimeMaxSec=' + str(spec['timeout_seconds'] * len(steps) + 30),
               '--property=WorkingDirectory=' + str(root), '--property=UMask=0077']
    command += ['/usr/bin/python3', str(root / 'run_bftree.py'), 'inside', str(root)]
    new(root / 'launch.txt', shlex.join(command) + '\n')
    subprocess.run(command, check=True)
    if kind in ('screen', 'tuning'):
        guard_command = command.copy()
        guard_command[guard_command.index('--unit=' + unit)] = '--unit=' + unit.replace('.service', '-guard.service')
        guard_command[-3:] = [str(root / 'guard_bftree.py'), str(root)]
        subprocess.run(guard_command, check=True)
    print(json.dumps(dict(root=str(root), scratch=str(scratch), unit=unit), indent=2), flush=True)


def run_step(root, spec, step, lock):
    label, argv = step['label'], step['argv']
    new(root / (label + '-command.txt'), shlex.join(argv) + '\n')
    environment = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
                   k not in ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_ARENA_MAX', 'MALLOC_CONF')}
    environment.update(LC_ALL='C', TZ='UTC', RUST_BACKTRACE='1')
    monitors = []
    streams = []
    wrapper = None
    child = child_ticks = None
    try:
        stream = (root / (label + '.log')).open('x')
        streams.append(stream)
        wrapper = subprocess.Popen(['/usr/bin/time', '-v', '-o', str(root / (label + '-time.log'))] + argv,
            stdout=stream, stderr=subprocess.STDOUT, env=environment, pass_fds=(lock.fileno(),))
        status(root, step=label, wrapper_pid=wrapper.pid, wrapper_start_ticks=ticks(wrapper.pid))
        child = None
        for _ in range(100):
            kids = pathlib.Path('/proc', str(wrapper.pid), 'task', str(wrapper.pid), 'children')
            if kids.exists():
                for pid in kids.read_text().split():
                    if pathlib.Path('/proc', pid, 'exe').resolve() == pathlib.Path(argv[0]):
                        child = int(pid)
                        break
            if child is not None or wrapper.poll() is not None:
                break
            time.sleep(.02)
        require(child is not None, 'native child exited before identity binding; inspect log')
        child_ticks = ticks(child)
        status(root, ycsb_pid=child, ycsb_start_ticks=child_ticks)
        for name, command in ((label + '-sampler.log', ['bash', str(root / 'sample_process_system_io.sh'),
                 str(child), child_ticks, 'nvme1n1', str(root / (label + '-cpu-io.tsv')), '250']),
                (label + '-iostat.log', ['iostat', '-y', '-t', '-x', '-c', '-d', '-m', 'nvme1n1', '1'])):
            output = (root / name).open('x')
            streams.append(output)
            monitors.append(subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT, env=environment))
        deadline = time.monotonic() + spec['timeout_seconds']
        io_reports = {}
        if spec['kind'] != 'gate':
            from inspect_native_io import PhaseProgress, SnapshotRace
            from inspect_bftree_io import snapshot
            from sample_bftree_memory import MemoryObserver
            progress = PhaseProgress()
            memory = MemoryObserver(root, spec['database'])
            next_memory_sample = 0
            cleanup = False
        with (root / (label + '.log')).open() as progress_log:
            while wrapper.poll() is None:
                if spec['kind'] != 'gate':
                    if spec.get('preallocate_bytes', 0):
                        try:
                            size = pathlib.Path(spec['database']).stat().st_size
                        except FileNotFoundError:
                            size = 0  # Native startup has not created its private file yet.
                        require(size <= spec['preallocate_bytes'],
                                'data reservation exhausted; file-growth-free candidate invalid')
                    fresh = progress_log.read()
                    was_cleanup = cleanup
                    cleanup = cleanup or 'BFTREE_SNAPSHOT_BEGIN' in fresh or 'BFTREE_CLOSE_BEGIN' in fresh
                    phase = progress.feed(fresh)
                    if time.monotonic() >= next_memory_sample or cleanup != was_cleanup:
                        try:
                            memory.sample('cleanup' if cleanup else progress.phase or 'load', child, child_ticks)
                        except FileNotFoundError:
                            wrapper.wait(timeout=2)
                        next_memory_sample = time.monotonic() + 5
                    # Wait for actual backing data, not merely an empty opened
                    # file while all records still fit in the circular buffer.
                    if phase and phase not in io_reports and pathlib.Path(spec['database']).stat().st_size > 0:
                        try:
                            report = snapshot(child, child_ticks, argv[0], spec['database'], spec['wal_backend'],
                                              spec.get('wal_enabled', True))
                        except SnapshotRace:
                            pass  # Next positive heartbeat provides a new sample.
                        else:
                            put_json(root / ('native-io-' + phase + '.json'), report)
                            io_reports[phase] = report
                require(time.monotonic() < deadline, 'bounded native deadline exceeded')
                time.sleep(.2)
        status(root, native_exit=wrapper.returncode)
        require(wrapper.returncode == 0, 'native failure in ' + label)
        if spec['kind'] != 'gate':
            require(set(io_reports) == {'load', 'run'}, 'missing load/run direct-I/O evidence')
            memory.finish()
    except BaseException as error:
        # Scored children are stopped by the detached controller through the
        # identity-bound guard, not an untracked native kill from this worker.
        if spec['kind'] in ('workload', 'screen', 'tuning') and wrapper is not None and wrapper.poll() is None:
            put_json(root / 'guard-trigger.json', dict(reason=repr(error), requested_utc=stamp(),
                native_pid=child, native_start_ticks=child_ticks))
            while wrapper.poll() is None:
                time.sleep(.2)
        raise
    finally:
        for monitor in monitors:
            if monitor.poll() is None:
                monitor.terminate()
            monitor.wait(timeout=10)
        for stream in streams:
            stream.close()
    text = (root / (label + '.log')).read_text()
    require(step['marker'] in text, 'missing completion marker in ' + label)
    require(not re.search(r'panicked at|BFTREE_UNCLEAN_CLOSE|BFTREE_GATE_FAILED|_FAILED: Count=[1-9]', text),
            'native correctness/operation failure')
    timing = (root / (label + '-time.log')).read_text()
    hwm = re.findall(r'Maximum resident set size \(kbytes\): ([0-9]+)', timing)
    require(len(hwm) == 1 and int(hwm[0]) > 0, 'missing whole-process HWM')
    if 'rss_limit_bytes' in spec:
        require(int(hwm[0]) * 1024 <= spec['rss_limit_bytes'], 'process RSS/HWM exceeded budget')
    metrics = dict(re.findall(r'^((?:Load|Run) (?:runtime\(sec\)|throughput\(ops/sec\)|operations\(ops\)|cleanup\(sec\))): (\S+)$', text, re.M))
    if spec['kind'] != 'gate':
        require(metrics.get('Load operations(ops)') == str(spec['records']) and
                metrics.get('Run operations(ops)') == str(spec['transactions']), 'incomplete run')
        final_snapshot = spec.get('snapshot_on_close', True)
        if 'snapshot_support' in spec:
            require(' snapshot_support=' + str(spec['snapshot_support']).lower() + ' ' in text,
                    'native snapshot support differs from intended policy')
        require('clean_snapshot=' + str(final_snapshot).lower() + ' errors=0' in text,
                'incorrect final snapshot policy')
        require(re.search(r'BFTREE_STATS reads=[0-9]+ missing=0 ', text), 'missing requested record')
    return dict(label=label, exit=0, hwm_kib=int(hwm[0]), metrics=metrics)


def inside(root):
    require(os.getuid() != 0 and root.parent == pathlib.Path('/home/ubuntu') and
            root.name.startswith('axiom-bftree-') and pathlib.Path(__file__).resolve().parent == root,
            'use a private frozen non-root service')
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=root, check=True)
    require(not (root / 'tracked-service.status').exists(), 'run already attempted')
    spec = json.loads((root / 'spec.json').read_text())
    service = subprocess.check_output(['systemctl', 'show', spec['unit'], '-p', 'MainPID', '-p', 'KillMode'], text=True)
    require(dict(line.split('=', 1) for line in service.splitlines()) ==
            dict(MainPID=str(os.getpid()), KillMode='control-group'), 'service ownership mismatch')
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    actual_slack = int(pathlib.Path('/proc/self/timerslack_ns').read_text())
    require(actual_slack == spec['timer_slack_ns'], 'timer slack setting was not applied')
    require(resource.getrlimit(resource.RLIMIT_NOFILE)[0] >= 1048576, 'NOFILE too small')
    database = pathlib.Path(spec['database'])
    require(database.parent.parent == pathlib.Path('/mnt/nvme1') and
            database.parent.name.startswith('axiom-bftree-') and not any(database.parent.iterdir()),
            'scratch must be a new empty private directory')
    require(shutil.disk_usage(database.parent).free > 64 * 1024**3, 'insufficient NVMe space')
    reservation = spec.get('preallocate_bytes', 0) * (2 if spec['kind'] == 'gate' else 1)
    require(shutil.disk_usage(database.parent).free > 64 * 1024**3 + reservation,
            'insufficient space for reservation plus64GiB floor')
    with LOCK.open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(subprocess.run(['pgrep', '-x', 'ycsb|axiom-ycsb|rocks-ycsb|db_bench|fio|splinterdb_test'],
                              stdout=subprocess.DEVNULL).returncode == 1, 'competing benchmark')
        status(root, state='RUNNING', kind=spec['kind'], unit=spec['unit'], service_scope='system',
               result_dir=root, started_utc=stamp(), service_pid=os.getpid(),
               service_start_ticks=ticks(os.getpid()), engine='bftree', database=database)
        status(root, timer_slack_ns=actual_slack)
        try:
            results = [run_step(root, spec, step, lock) for step in spec['steps']]
            subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=root, check=True)
            storage = {p.name: dict(bytes=p.stat().st_size, allocated_bytes=p.stat().st_blocks * 512)
                       for p in database.parent.iterdir() if p.is_file()}
            summary = dict(validation='PASS', kind=spec['kind'],
                durability=spec['durability'], steps=results, storage=storage, finished_utc=stamp(),
                scope='GATE_ONLY' if spec['kind'] == 'gate' else 'PILOT_ONLY_NOT_DURABILITY_EQUIVALENT')
            if spec['kind'] in ('screen', 'tuning'):
                from validate_bftree import check
                validated = check(root, verify_hashes=False, summary_override=summary)
                put_json(root / 'TUNING-VALIDATION.json', validated)
                summary['scope'] = validated['scope']
            put_json(root / 'summary.json', summary)
            status(root, state='EXITED', exit=0, validation='PASS', finished_utc=stamp())
            new(root / 'completed-results.sha256', ''.join(digest(p) + '  ' + p.name + '\n'
                for p in sorted(root.iterdir()) if p.is_file()))
        except BaseException as error:
            status(root, state='FAILED', validation='FAIL', error=repr(error), finished_utc=stamp())
            raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('gate', 'pilot', 'trial', 'screen', 'tuning', 'inside'))
    parser.add_argument('root', type=pathlib.Path, nargs='?')
    parser.add_argument('--clients', type=int, default=96)
    parser.add_argument('--wal-segment', type=int, default=32768)
    parser.add_argument('--wal-flush-us', type=int, default=10)
    parser.add_argument('--timer-slack-ns', type=int, default=50000)
    parser.add_argument('--wal-backend', choices=('Std', 'StdDirect'), default='Std')
    parser.add_argument('--wal-enabled', choices=('true', 'false'), default='true')
    parser.add_argument('--min-record', type=int, default=4)
    parser.add_argument('--max-record', type=int, default=2048)
    parser.add_argument('--page-bytes', type=int, default=16384)
    parser.add_argument('--data-backend', choices=('StdDirect', 'IoUringBlocking', 'IoUringPolling'), default='StdDirect')
    parser.add_argument('--diagnostic-pair-bytes', type=int, choices=(32,))
    parser.add_argument('--preallocate-bytes', type=int, default=0)
    parser.add_argument('--gate-buffer-bytes', type=int, default=33554432)
    args = parser.parse_args()
    if args.action == 'inside':
        inside(args.root.resolve())
    else:
        prepare(args.action, args.root, args.clients, args.wal_segment, args.wal_flush_us,
                args.timer_slack_ns, args.wal_backend, args.min_record, args.max_record, args.page_bytes,
                args.data_backend, args.diagnostic_pair_bytes, args.wal_enabled == 'true',
                args.preallocate_bytes, args.gate_buffer_bytes)
