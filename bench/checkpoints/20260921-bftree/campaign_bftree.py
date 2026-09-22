#!/usr/bin/env python3
"""One-shot detached, RSS-budgeted Bf-Tree 5B A-F sweep; no final snapshot.

Each arm owns a fresh database and tracked system service. Only a validated,
inactive predecessor's two exact payload files may be retired for its successor.
Failed/stopped arms halt the queue and retain their payload. No automatic retry.
"""
import argparse
import fcntl
import json
import os
import pathlib
import re
import resource
import shlex
import shutil
import stat
import subprocess
import tempfile
import time

from run_bftree import BUILD, LOCK, REPO, digest, new, put_json, require, run_step, stamp, status, ticks
from validate_bftree import (OPERATIONS, check, DEFAULT_MEMORY_PROFILE,
                            LARGER_MEMORY_PROFILE, HIGH_MEMORY_PROFILE, PAPER_MEMORY_PROFILE, MEMORY_PROFILES)

SOURCE = pathlib.Path(__file__).resolve().parent
ORDER = 'ABCDEF'
RSS_LIMIT = MEMORY_PROFILES[DEFAULT_MEMORY_PROFILE][1]
BUFFER_PROFILES = {4: DEFAULT_MEMORY_PROFILE, 8: LARGER_MEMORY_PROFILE, 64: HIGH_MEMORY_PROFILE,
                   222: PAPER_MEMORY_PROFILE}
START_FREE = 2800000000000
WAL_OFF_START_FREE = 1250000000000  # ~1TB projected data; no retained WAL or snapshot.
WAL_OFF_PROFILE = 'wal_off_5b_A_20260921'
PREALLOCATED_5B_BYTES = 1280 * 1024**3
DISK_RESERVE = 64 * 1024**3
ROOT_RESERVE = 384 * 1024**2
TIMEOUT = 7 * 24 * 3600
PROFILES = dict(A=(.5, .5, 0, 0, 0), B=(.95, .05, 0, 0, 0),
                C=(1, 0, 0, 0, 0), D=(.95, 0, .05, 0, 0),
                E=(0, 0, .05, .95, 0), F=(.5, 0, 0, 0, .5))
FROZEN = ('campaign_bftree.py', 'run_bftree.py', 'validate_bftree.py',
          'inspect_bftree_io.py', 'sample_bftree_memory.py', 'progress.py')


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def command(argv, cwd=None):
    return subprocess.check_output(argv, cwd=cwd, text=True).strip()


def live(unit):
    return dict(line.split('=', 1) for line in command(
        ['systemctl', 'show', unit, '-p', 'MainPID', '-p', 'ActiveState']).splitlines())


def same_process(pid, start_ticks):
    try:
        return ticks(int(pid)) == str(start_ticks)
    except (FileNotFoundError, ProcessLookupError):
        return False


def hashes(root, name, paths):
    new(root / name, ''.join(digest(p) + '  ' + str(p.relative_to(root)) + '\n' for p in paths))


def verify_hashes(root, name):
    subprocess.run(['sha256sum', '--check', '--quiet', name], cwd=root, check=True)


def publish(root, state, **values):
    contents = dict(state=state, updated_utc=stamp(), controller_pid=os.getpid(), **values)
    pending = root / 'campaign-status.json.tmp'
    pending.write_text(json.dumps(contents, indent=2) + '\n')
    pending.replace(root / 'campaign-status.json')


def validate_plan(plan):
    wal_off = plan.get('comparison_profile') == WAL_OFF_PROFILE
    preallocate_bytes = plan.get('preallocate_bytes', 0)
    require(type(preallocate_bytes) is int and (preallocate_bytes == 0 or
            wal_off and preallocate_bytes == PREALLOCATED_5B_BYTES), 'unsupported5B preallocation policy')
    require(plan['order'] == (['A'] if wal_off else list(ORDER)) and plan['operations'] == OPERATIONS and
            plan['records'] == 5000000000 and plan['clients'] == 96, 'changed workload contract')
    require(plan.get('diagnostic_pair_bytes') is None, 'small-record diagnostic is not a 5B comparison')
    memory_profile = plan.get('memory_profile', DEFAULT_MEMORY_PROFILE)
    require(memory_profile in MEMORY_PROFILES, 'unknown memory profile')
    require(memory_profile == DEFAULT_MEMORY_PROFILE or wal_off,
            'larger memory profile is authorized only for WAL-off A')
    buffer_bytes, rss_limit = MEMORY_PROFILES[memory_profile]
    if memory_profile == PAPER_MEMORY_PROFILE:
        require('aligned_buffer_capacity' in plan.get('native_patches', []),
                'non-power-of-two capacity patch missing')
    require(plan['buffer_bytes'] == buffer_bytes and plan['page_bytes'] in (16384, 32768) and
            plan['rss_limit_bytes'] == rss_limit, 'changed RSS/buffer geometry')
    require(plan['page_bytes'] // 4096 <= plan['min_record_bytes'] <= 142 <=
            plan['max_record_bytes'] <= 2048, 'invalid native record-size bounds')
    require(plan['wal_backend'] == 'Std' and
            plan['data_backend'] in ('StdDirect', 'IoUringBlocking') and
            plan['snapshot_on_close'] is False and plan['snapshot_support'] is False and
            plan['wal_enabled'] is (not wal_off),
            'changed logged/direct-data/disposable policy')
    require(plan['wal_segment_bytes'] == 32768 and plan['wal_flush_us'] == 10 and
            plan['timer_slack_ns'] == 50000, 'changed gated WAL settings')
    require(plan['disk_reserve_bytes'] == DISK_RESERVE and
            plan['start_free_bytes'] == max(WAL_OFF_START_FREE if wal_off else START_FREE,
                                            preallocate_bytes + DISK_RESERVE),
            'changed storage reserve')
    require(re.fullmatch(r'[a-z0-9_]{8}', plan['tag']) and
            plan['unit'] == 'axiom-ycsb-native-calibration-bftree-sweep-' + plan['tag'] + '.service',
            'controller identity mismatch')
    require(plan['retire_validated_predecessor_payload'] is True and plan['retain_final_payload'] is True,
            'changed scratch ownership policy')


def properties(letter, database, plan):
    require(letter in ORDER, 'unrequested workload')
    validate_plan(plan)
    props = dict(recordcount=5000000000, operationcount=OPERATIONS[letter], workload='core',
        loadthreadcount=96, runthreadcount=96, readallfields='true', writeallfields='true',
        requestdistribution='latest' if letter == 'D' else 'zipfian', insertorder='hashed',
        keyencoding='uint64be', fieldcount=1, fieldlength=120, field_len_dist='constant',
        status='true', measurementtype='hdrhistogram', minscanlength=1, maxscanlength=100,
        scanlengthdistribution='uniform')
    props.update(dict(zip(('readproportion', 'updateproportion', 'insertproportion',
                           'scanproportion', 'readmodifywriteproportion'), PROFILES[letter])))
    props.update({'status.interval': 10, 'bftree.path': str(database),
        'bftree.buffer_bytes': plan['buffer_bytes'], 'bftree.page_bytes': plan['page_bytes'],
        'bftree.min_record_bytes': plan['min_record_bytes'],
        'bftree.max_record_bytes': plan['max_record_bytes'],
        'bftree.wal_segment_bytes': 32768, 'bftree.wal_flush_us': 10,
        'bftree.wal_backend': 'Std', 'bftree.data_backend': plan['data_backend'],
        'bftree.wal_enabled': str(plan['wal_enabled']).lower(),
        'bftree.preallocate_bytes': plan.get('preallocate_bytes', 0),
        'bftree.snapshot_on_close': 'false'})
    return props


def service_command(unit, root, script_args, timeout):
    # Deliberately NO MemoryMax: the user's cap is process RSS, not kernel WAL cache.
    return ['sudo', '-n', 'systemd-run', '--unit=' + unit, '--uid=ubuntu', '--gid=ubuntu',
        '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        '--property=LimitCORE=0', '--property=TasksMax=1024', '--property=TimeoutStopSec=15',
        '--property=TimerSlackNSec=50000ns', '--property=RuntimeMaxSec=' + str(timeout),
        '--property=WorkingDirectory=' + str(root), '--property=UMask=0077',
        '/usr/bin/python3'] + list(map(str, script_args))


def check_gate(gate, wal_enabled=True, preallocate_bytes=0):
    summary = json.loads((gate / 'summary.json').read_text())
    spec = json.loads((gate / 'spec.json').read_text())
    require(spec.get('wal_enabled', True) == wal_enabled and spec.get('diagnostic_pair_bytes') is None,
            'gate must cover the intended WAL policy and standard 142-byte profile')
    require(bool(spec.get('preallocate_bytes', 0)) == bool(preallocate_bytes),
            'gate must cover the preallocation policy')
    require(summary['kind'] == 'gate' and summary['validation'] == 'PASS' and
            {s['label'] for s in summary['steps']} == {'create', 'recover', 'create_no_snapshot'},
            'missing snapshot/no-snapshot correctness coverage')
    require(spec['wal_backend'] == 'Std' and
            spec['build_ycsb_sha256'] == digest(BUILD / 'cpp-build/frozen-harness/ycsb'),
            'gate does not bind the current logged build')
    require(spec.get('data_backend', 'StdDirect') in ('StdDirect', 'IoUringBlocking'),
            'unsupported gated data backend for this non-polling host')
    require(spec['page_bytes'] in (16384, 32768) and
            spec['page_bytes'] // 4096 <= spec['min_record_bytes'] <= 142 <=
            spec['max_record_bytes'] <= 2048, 'unsupported gated page/record geometry')
    tracked = fields(gate / 'tracked-service.status')
    require(tracked['state'] == 'EXITED' and tracked['validation'] == 'PASS' and
            live(spec['unit']) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'gate still active/failed')
    verify_hashes(gate, 'completed-results.sha256')
    return spec


def prepare(gate, wal_enabled=True, preallocate_bytes=0, buffer_gib=4):
    require(type(buffer_gib) is int and buffer_gib in BUFFER_PROFILES, 'unsupported buffer capacity')
    require(buffer_gib == 4 or not wal_enabled, 'larger buffer profile requires WAL-off A')
    memory_profile = BUFFER_PROFILES[buffer_gib]
    buffer_bytes, rss_limit = MEMORY_PROFILES[memory_profile]
    require(type(preallocate_bytes) is int and (preallocate_bytes == 0 or
            not wal_enabled and preallocate_bytes == PREALLOCATED_5B_BYTES),
            'unsupported5B preallocation policy')
    accepted = check_gate(gate, wal_enabled, preallocate_bytes)
    if memory_profile == PAPER_MEMORY_PROFILE:
        require(accepted.get('buffer_bytes') in (3145728, 50331648) and
                'aligned_buffer_capacity' in accepted['native_patches'],
                'paper-ratio capacity requires a non-power-of-two correctness gate')
    start_free = max(START_FREE if wal_enabled else WAL_OFF_START_FREE,
                     preallocate_bytes + DISK_RESERVE)
    require(shutil.disk_usage('/home/ubuntu').free > 1024**3, 'root artifact headroom')
    require(shutil.disk_usage('/mnt/nvme1').free > start_free, 'insufficient initial 5B scratch headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-bftree-5b.20260921.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    (root / 'provenance').mkdir()
    tag = root.name.rsplit('.', 1)[1]
    for name in FROZEN:
        shutil.copy2(SOURCE / name, root / name)
    for name in ('sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh'):
        shutil.copy2(REPO / 'bench' / name, root / name)
    shutil.copy2(REPO / 'bench/checkpoints/20260920-wiredtiger-leanstore/inspect_native_io.py',
                 root / 'inspect_native_io.py')
    shutil.copy2(BUILD / 'cpp-build/frozen-harness/ycsb', root / 'ycsb')
    subprocess.run(['tar', '-czf', str(root / 'provenance/adapter-source.tar.gz'), '-C', str(REPO),
                    'third_party/YCSB-cpp/bftree', 'bench/checkpoints/20260921-bftree'], check=True)
    for name in ('spec.json', 'summary.json', 'completed-results.sha256', 'tracked-service.status'):
        shutil.copy2(gate / name, root / 'provenance' / ('gate-' + name))
    plan = dict(tag=tag, unit='axiom-ycsb-native-calibration-bftree-sweep-' + tag + '.service',
        order=list(ORDER) if wal_enabled else ['A'], operations=OPERATIONS, records=5000000000, clients=96,
        memory_profile=memory_profile, buffer_bytes=buffer_bytes,
        page_bytes=accepted['page_bytes'], rss_limit_bytes=rss_limit,
        min_record_bytes=accepted['min_record_bytes'], max_record_bytes=accepted['max_record_bytes'],
        wal_enabled=wal_enabled, wal_backend='Std', data_backend=accepted.get('data_backend', 'StdDirect'),
        preallocate_bytes=preallocate_bytes,
        snapshot_on_close=False,
        snapshot_support=False,
        wal_segment_bytes=32768, wal_flush_us=10, timer_slack_ns=50000,
        start_free_bytes=start_free, disk_reserve_bytes=DISK_RESERVE,
        retire_validated_predecessor_payload=True, retain_final_payload=True,
        gate=str(gate), gate_summary_sha256=digest(gate / 'summary.json'),
        binary_sha256=digest(root / 'ycsb'), upstream_commit=accepted['upstream_commit'],
        native_patches=accepted['native_patches'], prepared_utc=stamp(),
        durability=('NATIVE_WAL_WAIT_FOR_BUFFERED_WRITE_NO_SNAPSHOT_SUPPORT_CRASH_REPLAY_INCOMPLETE'
                    if wal_enabled else 'NO_WAL_DISPOSABLE_NO_CRASH_RECOVERY'),
        shared_harness_sha256='81afa865e4197d51d8e00a5ecebb9e3b3a063509e50820bd87c6356b0fb0f9f9')
    if not wal_enabled:
        plan['comparison_profile'] = WAL_OFF_PROFILE
    validate_plan(plan)
    put_json(root / 'campaign.json', plan)
    hashes(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    launch = service_command(plan['unit'], root, [root / 'campaign_bftree.py', 'inside', root],
                             TIMEOUT * len(plan['order']) + 3600)
    new(root / 'launch.txt', shlex.join(launch) + '\n')
    print(json.dumps(dict(root=str(root), unit=plan['unit'], launch=launch), indent=2))
    return root


def prepare_arm(root, plan, letter, predecessor):
    verify_hashes(root, 'campaign-inputs.sha256')
    require(shutil.disk_usage('/mnt/nvme1').free > plan['start_free_bytes'], 'insufficient scratch before new arm')
    require(shutil.disk_usage(root).free > ROOT_RESERVE, 'root artifact space low')
    arm = root / 'runs' / letter
    arm.mkdir()  # Never reuse a partial or completed run directory.
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-bftree-5b-' + plan['tag'] + '-' + letter + '.',
                                           dir='/mnt/nvme1'))
    database = scratch / 'database'
    identity = scratch.stat()
    for name in ('sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh'):
        shutil.copy2(root / name, arm / name)
    os.link(root / 'ycsb', arm / 'ycsb')
    props = properties(letter, database, plan)
    new(arm / 'workload.properties', ''.join(str(k) + '=' + str(v) + '\n' for k, v in props.items()))
    argv = [str(arm / 'ycsb'), '-load', '-run', '-db', 'bftree', '-P', str(arm / 'workload.properties')]
    unit = 'axiom-ycsb-postload-native-bftree-' + letter.lower() + '-5b-' + plan['tag'] + '.service'
    spec = dict(kind='workload', workload=letter, unit=unit, database=str(database),
        campaign_root=str(root), predecessor=predecessor, scratch_device=identity.st_dev,
        scratch_inode=identity.st_ino, timeout_seconds=TIMEOUT,
        steps=[dict(label='run', argv=argv, marker='BFTREE_STATS ')],
        records=plan['records'], transactions=OPERATIONS[letter], clients=96,
        wal_segment_bytes=32768, wal_flush_us=10, wal_backend='Std', timer_slack_ns=50000,
        wal_enabled=plan['wal_enabled'],
        preallocate_bytes=plan.get('preallocate_bytes', 0),
        memory_profile=plan.get('memory_profile', DEFAULT_MEMORY_PROFILE),
        buffer_bytes=plan['buffer_bytes'], snapshot_on_close=False, snapshot_support=False,
        rss_limit_bytes=plan['rss_limit_bytes'],
        page_bytes=plan['page_bytes'], min_record_bytes=plan['min_record_bytes'],
        max_record_bytes=plan['max_record_bytes'], data_backend=plan['data_backend'],
        build_ycsb_sha256=plan['binary_sha256'], upstream_commit=plan['upstream_commit'],
        native_patches=plan['native_patches'], durability=plan['durability'])
    put_json(arm / 'spec.json', spec)
    hashes(arm, 'input.sha256', sorted(p for p in arm.iterdir() if p.is_file()))
    launch = service_command(unit, arm, [root / 'campaign_bftree.py', 'arm', arm], TIMEOUT + 30)
    new(arm / 'launch.txt', shlex.join(launch) + '\n')
    return arm, spec, launch


def arm_inside(arm):
    root = arm.parent.parent
    require(os.getuid() != 0 and root == SOURCE and arm == root / 'runs' / arm.name and
            arm.name in ORDER and arm.resolve() == arm, 'not a frozen private arm')
    verify_hashes(root, 'campaign-inputs.sha256')
    verify_hashes(arm, 'input.sha256')
    plan = json.loads((root / 'campaign.json').read_text())
    validate_plan(plan)
    spec = json.loads((arm / 'spec.json').read_text())
    require(spec['workload'] == arm.name and spec['campaign_root'] == str(root) and
            spec['build_ycsb_sha256'] == digest(arm / 'ycsb') == plan['binary_sha256'], 'arm provenance mismatch')
    require(spec['buffer_bytes'] == plan['buffer_bytes'] and
            spec['rss_limit_bytes'] == plan['rss_limit_bytes'] and
            spec.get('memory_profile', DEFAULT_MEMORY_PROFILE) ==
            plan.get('memory_profile', DEFAULT_MEMORY_PROFILE), 'arm memory policy mismatch')
    require(live(spec['unit']) == {'MainPID': str(os.getpid()), 'ActiveState': 'active'}, 'arm unit mismatch')
    service = dict(line.split('=', 1) for line in command(['systemctl', 'show', spec['unit'],
                  '-p', 'KillMode', '-p', 'MemoryMax']).splitlines())
    require(service == dict(KillMode='control-group', MemoryMax='infinity'), 'incorrect process ownership/RAM cap')
    require(not (arm / 'tracked-service.status').exists(), 'arm already attempted')
    require(int(pathlib.Path('/proc/self/timerslack_ns').read_text()) == 50000, 'incorrect timer slack')
    require(resource.getrlimit(resource.RLIMIT_NOFILE)[0] >= 1048576, 'NOFILE cap too small')
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    scratch = pathlib.Path(spec['database']).parent
    validate_scratch(spec, scratch)
    require(not any(scratch.iterdir()), 'scratch is not fresh')
    with LOCK.open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(subprocess.run(['pgrep', '-x', 'ycsb|axiom-ycsb|rocks-ycsb|db_bench|fio|splinterdb_test'],
                               stdout=subprocess.DEVNULL).returncode == 1, 'competing benchmark')
        status(arm, state='RUNNING', kind='workload', unit=spec['unit'], service_scope='system',
            result_dir=arm, started_utc=stamp(), service_pid=os.getpid(), service_start_ticks=ticks(os.getpid()),
            engine='bftree', database=spec['database'], workload_letter=arm.name,
            records=5000000000, operations=OPERATIONS[arm.name], threads=96, load_threads=96,
            timer_slack_ns=50000, buffer_bytes=plan['buffer_bytes'],
            rss_limit_bytes=plan['rss_limit_bytes'], snapshot_on_close='false',
            wal='enabled' if plan['wal_enabled'] else 'disabled')
        try:
            result = run_step(arm, spec, spec['steps'][0], lock)
            verify_hashes(root, 'campaign-inputs.sha256')
            verify_hashes(arm, 'input.sha256')
            storage = {}
            for path in scratch.iterdir():
                info = path.stat(follow_symlinks=False)
                require(stat.S_ISREG(info.st_mode), 'unexpected non-file payload')
                storage[path.name] = dict(bytes=info.st_size, allocated_bytes=info.st_blocks * 512,
                                          inode=info.st_ino, device=info.st_dev)
            summary = dict(validation='PASS', kind='workload', durability=spec['durability'],
                steps=[result], storage=storage, finished_utc=stamp(), scope='5B_WORKLOAD')
            validated = check(arm, verify_hashes=False, summary_override=summary)
            put_json(arm / 'summary.json', summary)
            put_json(arm / 'WORKLOAD-VALIDATION.json', validated)
            status(arm, state='EXITED', exit=0, validation='PASS', finished_utc=stamp())
            hashes(arm, 'completed-results.sha256', sorted(p for p in arm.iterdir() if p.is_file()))
        except BaseException as error:
            status(arm, state='FAILED', validation='FAIL', error=repr(error), finished_utc=stamp())
            raise


def validate_scratch(spec, scratch):
    require(scratch.parent == pathlib.Path('/mnt/nvme1') and scratch.resolve() == scratch and
            not scratch.is_symlink() and scratch.name.startswith('axiom-bftree-5b-') and
            pathlib.Path(spec['database']) == scratch / 'database', 'unowned scratch path')
    info = scratch.stat()
    require((info.st_dev, info.st_ino) == (spec['scratch_device'], spec['scratch_inode']),
            'scratch device/inode changed')


def completed(arm, spec):
    tracked = fields(arm / 'tracked-service.status')
    require(tracked['state'] == 'EXITED' and tracked.get('validation') == 'PASS' and
            tracked.get('exit') == '0' and tracked['unit'] == spec['unit'] and
            tracked['result_dir'] == str(arm), 'predecessor not valid/terminal')
    require(live(spec['unit']) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'predecessor still active')
    for name in ('service', 'ycsb', 'wrapper'):
        require(not same_process(tracked[name + '_pid'], tracked[name + '_start_ticks']),
                'predecessor process still present')
    verify_hashes(arm, 'input.sha256')
    verify_hashes(arm, 'completed-results.sha256')
    result = check(arm)
    require(result == json.loads((arm / 'WORKLOAD-VALIDATION.json').read_text()), 'validated result changed')
    return tracked, result


def retire_payload(arm, spec):
    tracked, result = completed(arm, spec)
    scratch = pathlib.Path(spec['database']).parent
    validate_scratch(spec, scratch)
    expected = {'database', 'database.wal'} if spec.get('wal_enabled', True) else {'database'}
    require({p.name for p in scratch.iterdir()} == expected, 'unexpected scratch entry; retain everything')
    receipt = dict(authorization='retire this campaign-owned validated predecessor for fresh next arm',
        root=str(arm), unit=spec['unit'], service_pid=tracked['service_pid'],
        scratch=str(scratch), started_utc=stamp(), files=result['storage'])
    put_json(arm / 'SCRATCH-REMOVAL-INTENT.json', receipt)
    fd = os.open(scratch, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        require((info.st_dev, info.st_ino) == (spec['scratch_device'], spec['scratch_inode']), 'scratch replaced')
        for name in sorted(expected):
            info = os.stat(name, dir_fd=fd, follow_symlinks=False)
            prior = result['storage'][name]
            require(stat.S_ISREG(info.st_mode) and (info.st_dev, info.st_ino, info.st_size) ==
                    (prior['device'], prior['inode'], prior['bytes']), 'payload identity changed')
        # Exact constant filenames, relative to the verified private directory FD.
        for name in sorted(expected):
            os.unlink(name, dir_fd=fd)
    finally:
        os.close(fd)
    require(not any(scratch.iterdir()), 'payload retirement incomplete')
    put_json(arm / 'SCRATCH-REMOVED.json', dict(receipt, finished_utc=stamp(),
        available_bytes=shutil.disk_usage(scratch).free, recoverable=False,
        retained='all root source, logs, metrics, validation and provenance'))


def budget_problem(hwm_bytes, swap_bytes, disk_free, root_free, rss_limit=RSS_LIMIT):
    require(rss_limit in {tier[1] for tier in MEMORY_PROFILES.values()}, 'unapproved RSS ceiling')
    if hwm_bytes > rss_limit:
        return f'native process RSS/HWM exceeds {rss_limit / 1024**3:.1f} GiB'
    if swap_bytes:
        return 'native process has swapped pages'
    if disk_free < DISK_RESERVE:
        return 'NVMe1 free space below 64 GiB safety reserve'
    if root_free < ROOT_RESERVE:
        return 'root result space below 384 MiB safety reserve'
    return None


def stop_arm(arm, spec, tracked, reason, observations):
    request = dict(requested_utc=stamp(), reason=reason, observations=observations,
        status_file=str(arm / 'tracked-service.status'), unit=spec['unit'],
        service_pid=int(tracked['service_pid']), service_start_ticks=tracked['service_start_ticks'],
        applies_only_to_started_utc=tracked['started_utc'])
    require(tracked['unit'] == spec['unit'] and same_process(request['service_pid'], request['service_start_ticks']),
            'stop target identity changed')
    put_json(arm / 'STOP-REQUEST.json', request)
    with (arm / 'guard-stop.log').open('x') as output:
        subprocess.run(['bash', str(arm / 'stop_tracked_ycsb_run.sh'), request['status_file'],
            spec['unit'], str(request['service_pid']), request['requested_utc']],
            stdout=output, stderr=subprocess.STDOUT, check=True, timeout=45)
    put_json(arm / 'STOPPED-RESULT.json', dict(request, finished_utc=stamp(),
        validation='INCOMPLETE_NOT_A_SCORE', receipt_consumed=True))
    raise RuntimeError('exact arm stopped: ' + reason)


def wait_arm(root, plan, arm, spec, results):
    launched = time.monotonic()
    next_observation = 0
    while True:
        state = live(spec['unit'])
        path = arm / 'tracked-service.status'
        tracked = fields(path) if path.exists() else None
        if tracked is None and time.monotonic() - launched < 30 and state['MainPID'] == '0':
            time.sleep(1)
            continue
        if state['MainPID'] == '0' and state['ActiveState'] in ('inactive', 'failed'):
            return completed(arm, spec)[1]
        require(state['ActiveState'] in ('active', 'activating', 'deactivating'), 'unexpected service state')
        if tracked and tracked.get('state') == 'RUNNING' and state['ActiveState'] == 'active':
            observations = dict(disk_free_bytes=shutil.disk_usage('/mnt/nvme1').free,
                                root_free_bytes=shutil.disk_usage(root).free)
            pid, pticks = tracked.get('ycsb_pid'), tracked.get('ycsb_start_ticks')
            if pid and pticks and same_process(pid, pticks):
                try:
                    values = dict(re.findall(r'^(VmHWM|VmRSS|VmSwap):\s+([0-9]+)',
                        pathlib.Path('/proc', pid, 'status').read_text(), re.M))
                except (FileNotFoundError, ProcessLookupError):
                    values = {}
                observations.update({k: int(v) * 1024 for k, v in values.items()})
            reason = budget_problem(observations.get('VmHWM', 0), observations.get('VmSwap', 0),
                                    observations['disk_free_bytes'], observations['root_free_bytes'],
                                    plan['rss_limit_bytes'])
            trigger = arm / 'guard-trigger.json'
            if trigger.exists():
                reason = 'native observer/runner failure: ' + json.loads(trigger.read_text())['reason']
            if time.monotonic() - launched > TIMEOUT:
                reason = 'seven-day per-arm safety deadline exceeded'
            if reason:
                stop_arm(arm, spec, tracked, reason, observations)
            if time.monotonic() >= next_observation:
                publish(root, 'RUNNING', active_workload=spec['workload'], active_root=str(arm),
                        active_unit=spec['unit'], active_service_pid=tracked['service_pid'],
                        active_started_utc=tracked['started_utc'], completed=results, observations=observations)
                next_observation = time.monotonic() + 5
        time.sleep(1)


def inside(root):
    require(os.getuid() != 0 and root == SOURCE and root.parent == pathlib.Path('/home/ubuntu') and
            root.resolve() == root and root.name.startswith('axiom-bftree-5b.'), 'not a frozen campaign')
    verify_hashes(root, 'campaign-inputs.sha256')
    plan = json.loads((root / 'campaign.json').read_text())
    validate_plan(plan)
    require(live(plan['unit']) == {'MainPID': str(os.getpid()), 'ActiveState': 'active'}, 'controller unit mismatch')
    require(not (root / 'tracked-service.status').exists(), 'campaign already attempted; no implicit retry')
    with (root / 'controller.lock').open('x') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        status(root, state='RUNNING', unit=plan['unit'], service_scope='system', result_dir=root,
               started_utc=stamp(), service_pid=os.getpid(), service_start_ticks=ticks(os.getpid()))
        results = {}
        predecessor = None
        active = None
        try:
            for letter in plan['order']:
                if predecessor:
                    prior_arm = pathlib.Path(predecessor['root'])
                    prior_spec = json.loads((prior_arm / 'spec.json').read_text())
                    retire_payload(prior_arm, prior_spec)
                arm, spec, launch = prepare_arm(root, plan, letter, predecessor)
                active = dict(workload=letter, root=str(arm), unit=spec['unit'])
                publish(root, 'LAUNCHING', active=active, completed=results)
                subprocess.run(launch, check=True)
                result = wait_arm(root, plan, arm, spec, results)
                results[letter] = dict(root=str(arm), load_ops_s=result['metrics']['Load throughput(ops/sec)'],
                    workload_ops_s=result['metrics']['Run throughput(ops/sec)'],
                    cleanup_seconds=result['metrics']['Run cleanup(sec)'], hwm_kib=result['hwm_kib'])
                predecessor = dict(root=str(arm), unit=spec['unit'],
                    status_sha256=digest(arm / 'tracked-service.status'),
                    result_sha256=digest(arm / 'WORKLOAD-VALIDATION.json'))
                publish(root, 'ARM_COMPLETE', active=active, completed=results)
            put_json(root / 'sweep-results.json', dict(validation='PASS', completed=results,
                plan_sha256=digest(root / 'campaign.json'), finished_utc=stamp()))
            status(root, state='EXITED', exit=0, validation='PASS', finished_utc=stamp())
            publish(root, 'COMPLETE', completed=results, retained_final_payload=str(arm))
        except BaseException as error:
            publish(root, 'HALTED', active=active, completed=results, error=repr(error))
            status(root, state='FAILED', validation='INCOMPLETE', error=repr(error), finished_utc=stamp())
            raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('prepare', 'start', 'inside', 'arm'))
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('--wal-enabled', choices=('true', 'false'), default='true')
    parser.add_argument('--preallocate-bytes', type=int, default=0)
    parser.add_argument('--buffer-gib', type=int, choices=tuple(BUFFER_PROFILES), default=4)
    args = parser.parse_args()
    target = args.root.resolve()
    if args.action == 'prepare':
        prepare(target, args.wal_enabled == 'true', args.preallocate_bytes, args.buffer_gib)
    elif args.action == 'start':
        verify_hashes(target, 'campaign-inputs.sha256')
        plan = json.loads((target / 'campaign.json').read_text())
        validate_plan(plan)
        require(not (target / 'tracked-service.status').exists(), 'campaign already started')
        subprocess.run(service_command(plan['unit'], target,
            [target / 'campaign_bftree.py', 'inside', target], TIMEOUT * len(plan['order']) + 3600), check=True)
    elif args.action == 'inside':
        inside(target)
    else:
        arm_inside(target)
