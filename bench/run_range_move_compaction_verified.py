#!/usr/bin/env python3
"""Matched fixed-work import/compaction lifecycles on the dedicated raw NVMe.

Directory mode is restricted to explicit correctness fixtures. Representative
runs require nvme2, a fresh whole-device reset for each arm, and external reports.
"""
import argparse
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import shutil
import signal
import stat
import subprocess
import sys
import time

from run_range_move_verified import (census, competitors as original_competitors, digest, parse_stdout_records,
    process_sample, require, retain_metadata, save, stop_process, utc)
import raw_pool_lifecycle
from verify_group_comparison import verify_group, verify_reused_control
from verify_parallel_protocol import verify_parallel, verify_records

ENVIRONMENT = {'PATH':'/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin',
               'LANG':'C','LC_ALL':'C','TZ':'UTC','MALLOC_ARENA_MAX':'16'}


def reap_after_sample_denial(child, expected_start, grace_seconds=1):
    """Accept a denied final sample only after reaping this exact child.

    /proc/io can become unreadable before /proc/stat reports a zombie. Keep
    wait4's exit status and resource receipt; a child that remains alive still
    fails monitoring. This grace is solely collector exit handling.
    """
    deadline = time.monotonic() + grace_seconds
    while True:
        fields = (Path('/proc') / str(child.pid) / 'stat').read_text().rsplit(') ', 1)[1].split()
        require(int(fields[19]) == expected_start, 'benchmark process identity changed')
        done, status, usage = os.wait4(child.pid, os.WNOHANG)
        if done:
            child.returncode = os.waitstatus_to_exitcode(status)
            return usage
        if time.monotonic() >= deadline:
            return None
        time.sleep(.005)


def competitors(exclude=()):
    found = original_competitors(exclude)
    rows = subprocess.check_output(['ps','-eo','pid=,comm='], text=True)
    for line in rows.splitlines():
        pid, name = line.split()
        if int(pid) not in exclude and name in {
                'range_move_cont', 'range_move_cand', 'mksquashfs', 'unsquashfs'}:
            found.append(line.strip())
    return found


def verify_selected(args):
    plan = json.loads(args.plan.read_text())
    require(digest(args.plan) == args.plan_sha256, 'selected plan changed')
    for name, expected in plan['inputs_sha256'].items():
        require(digest(Path(name)) == expected, 'sealed input changed: ' + name)
    for mode in ('release','asan'):
        state = json.loads(Path(plan['qualification'][mode]).read_text())
        require(state['state'] == state['final_input_seals'] == 'PASS', 'qualification incomplete')
        require(state['source'] == plan['source_root'], 'qualification source differs')
    source = Path(plan['source_root'])
    expected = json.loads(Path(plan['source_manifest']).read_text())
    actual = {str(p.relative_to(source)): digest(p) for p in source.rglob('*') if p.is_file()}
    require(actual == expected, 'frozen native source changed')
    for mode, path in plan['common_qualification'].items():
        state = json.loads(Path(path).read_text())
        require(state['state'] == state['final_input_seals'] == 'PASS', 'common harness qualification incomplete')
        require(state['source'] == plan['common_source_root'], 'common qualification source differs')
    common = Path(plan['common_source_root'])
    expected_common = json.loads(Path(plan['common_source_manifest']).read_text())
    require({str(p.relative_to(common)): digest(p) for p in common.rglob('*') if p.is_file()} == expected_common,
            'frozen common source changed')
    if plan.get('storage_backend') == 'raw':
        raw_source = Path(plan['raw_common_source_root'])
        expected_raw = json.loads(Path(plan['raw_common_source_manifest']).read_text())
        require({str(p.relative_to(raw_source)): digest(p) for p in raw_source.rglob('*') if p.is_file()} == expected_raw,
                'frozen raw export compatibility source changed')
        for path in plan['raw_common_qualification'].values():
            state = json.loads(Path(path).read_text())
            require(state['state'] == state['final_input_seals'] == 'PASS' and state['source'] == str(raw_source),
                    'raw export compatibility qualification incomplete')
    verify_group(plan)
    verify_parallel(plan)
    return plan


def run_arm(arm, args, packet, database, prepared=False):
    if not prepared:
        packet.mkdir()
    source = Path(arm['source_root'])
    argv = [arm['binary']['path'], '--live-destination', '--db-root', str(database),
            '--report-root', str(packet), '--keys', str(args.keys), '--value-bytes', '100',
            '--writer-key-window', str(args.keys), '--batch-size', '1000', '--writers', '1',
            '--warmup-timeout-seconds', str(args.warmup_timeout_seconds),
            '--writer-operations', str(args.keys // 2), '--finish-maintenance', '1']
    if args.raw_device:
        argv += ['--raw-device', args.raw_device]
    if arm['verification_workers'] != 1:
        argv += ['--verification-workers', str(arm['verification_workers'])]
    save(packet / 'invocation.json', {'argv': argv, 'environment': arm['environment'], 'started_utc': utc(),
                                    'database_root': str(database), 'binary_sha256': arm['binary']['sha256']})
    child = sampler = guard = None
    usage = None
    result = {'state': 'RUNNING'}
    begin = time.monotonic()
    artifact_volume = args.out if args.raw_device else args.db_parent
    initial_free = shutil.disk_usage(artifact_volume).free
    minimum_free = initial_free
    try:
        with (packet / 'phases.jsonl').open('x') as output, (packet / 'stderr.log').open('x') as errors, \
                (packet / 'resources.jsonl').open('x') as resources, \
                (packet / 'observer.log').open('x') as observer:
            child = subprocess.Popen(argv, cwd=packet, env=arm['environment'], stdout=output, stderr=errors,
                                     start_new_session=True)
            ident = process_sample(child.pid)
            save(packet / 'native-identity.json', ident)
            sampler = subprocess.Popen([sys.executable, str(source / 'bench/sample_axiom_io.py'), str(child.pid),
                                        str(packet / 'io.tsv'), '--start-ticks', str(ident['start_ticks']),
                                        '--device', 'nvme2n1' if args.raw_device else 'nvme1n1',
                                        '--interval-ms', '250'], stdout=observer, stderr=observer)
            guard = subprocess.Popen(['bash', str(source / 'bench/guard_benchmark_measurement.sh'), str(child.pid),
                                      str(packet / 'measurement.status'), '1'], stdout=observer, stderr=observer)
            last_competitor_check = 0
            while True:
                done, status, usage = os.wait4(child.pid, os.WNOHANG)
                if done:
                    child.returncode = os.waitstatus_to_exitcode(status)
                    break
                require(time.monotonic() - begin < args.timeout_seconds, 'arm exceeded the lifecycle deadline')
                if time.monotonic() - last_competitor_check >= 1:
                    require(not competitors((child.pid,)), 'competing build/test/measurement appeared during arm')
                    last_competitor_check = time.monotonic()
                try:
                    row = process_sample(child.pid, ident['start_ticks'])
                    require(row['status'].get('TracerPid', 0) == 0, 'benchmark was attached by a tracer')
                    row['filesystem_free_bytes'] = shutil.disk_usage(artifact_volume).free
                    minimum_free = min(minimum_free, row['filesystem_free_bytes'])
                    resources.write(json.dumps(row, separators=(',', ':')) + '\n')
                    resources.flush()
                except (FileNotFoundError, ProcessLookupError):
                    pass
                except PermissionError:
                    usage = reap_after_sample_denial(child, ident['start_ticks'])
                    if usage is None:
                        raise
                    break
                time.sleep(.25)
            result = {'state': 'EXITED', 'exit_code': child.returncode, 'wall_seconds': time.monotonic() - begin,
                      'user_seconds': usage.ru_utime, 'system_seconds': usage.ru_stime, 'peak_rss_kib': usage.ru_maxrss,
                      'major_faults': usage.ru_majflt, 'minor_faults': usage.ru_minflt,
                      'filesystem_input_blocks': usage.ru_inblock, 'filesystem_output_blocks': usage.ru_oublock,
                      'voluntary_context_switches': usage.ru_nvcsw, 'involuntary_context_switches': usage.ru_nivcsw,
                      'filesystem_initial_free_bytes': initial_free, 'filesystem_minimum_free_bytes_observed': minimum_free,
                      'filesystem_maximum_growth_bytes_observed': initial_free - minimum_free,
                      'filesystem_sampling_note': ('Artifact filesystem only; raw DB capacity is reported separately.' if args.raw_device else
                          '250ms volume-wide samples include reports and any unrelated volume activity; not an exact per-DB peak.')}
            save(packet / 'native-result.json', result)
            require(child.returncode == 0, f'benchmark exited {child.returncode}')
            require(sampler.wait(timeout=10) == 0, 'I/O observer failed')
            require(guard.wait(timeout=10) == 0, 'measurement guard rejected the arm')
        guard_text = (packet / 'measurement.status').read_text()
        require('state=VALID_COMPLETE\n' in guard_text, 'measurement guard did not complete cleanly')
        rows = parse_stdout_records((packet / 'phases.jsonl').read_text(), str(packet / 'phases.jsonl'))
        require(rows[-1].get('type') == 'result' and rows[-1].get('status') == 'PASS', 'missing verified lifecycle result')
        phases = {row['step']: row for row in rows if row.get('type') == 'phase'}
        require({'load', 'export', 'ingest', 'writer-finish', 'flush-destination', 'close-destination', 'close-source',
                 'drain-destination', 'drain-verify-source', 'drain-before-close-destination',
                 'drain-reopened-destination', 'drain-reopened-source',
                 'durable-lifecycle', 'verify-reopened-destination', 'verify-reopened-source',
                 'close-reopened-destination', 'close-reopened-source', 'verified-lifecycle'} <= phases.keys(),
                'incomplete durable/reopen accounting')
        profile = [row for row in rows if row.get('type') == 'profile']
        require(len(profile) == 1 and profile[0]['keys'] == args.keys and profile[0]['writer_key_window'] == args.keys and
                profile[0]['writer_operations'] == args.keys // 2 and profile[0]['finish_maintenance'] == 1 and
                profile[0]['value_bytes'] == 100 and profile[0]['writers'] == 1 and profile[0]['wal'] is False,
                'executed workload differs from its sealed plan')
        require(profile[0].get('storage_backend') == ('raw' if args.raw_device else 'directory') and
                profile[0].get('storage_path') == (args.raw_device or ''), 'executed storage backend differs')
        selected = json.loads(args.plan.read_text())
        expected_profile = dict(selected['representative_profile'])
        expected_profile.update(keys=args.keys, writer_key_window=args.keys, writer_operations=args.keys // 2)
        verify_records(rows, arm['verification_workers'], args.keys + args.keys // 2, argv)
        if arm['verification_workers'] != 1:
            expected_profile['verification_workers'] = arm['verification_workers']
        actual_profile = {k: v for k, v in profile[0].items() if k not in {'db_root', 'report_root'}}
        require(actual_profile == expected_profile, 'effective native configuration differs from the recorded baseline')
        if args.raw_device:
            require({'close-raw-pool', 'reopen-raw-pool', 'close-reopened-raw-pool'} <= phases.keys(),
                    'raw pool was not actually closed and reopened')
            pools = [row for row in rows if row.get('type') == 'raw-pool']
            require([row['step'] for row in pools] == ['empty-start', 'closed-before-reopen', 'reopened-pool',
                    'closed-after-verification'], 'missing raw pool accounting')
            require(all(row['capacity_bytes'] == raw_pool_lifecycle.CAPACITY_BYTES for row in pools) and
                    pools[0]['allocated_bytes'] == pools[0]['files'] == 0, 'raw pool geometry or empty start differs')
            result['raw_pool'] = pools
        writer = json.loads((packet / 'writer-summary.json').read_text())
        require(writer['acknowledged_operations'] == rows[-1]['acknowledged_operations'] and
                writer['acknowledged_operations'] == args.keys // 2 and writer['peak_immutable_sets_observed'] > 0,
                'missing foreground acknowledgment/warmup evidence')
        result.update(state='VERIFIED', phases=phases, writer=writer,
                      writer_ingest_interval=next(row for row in rows if row.get('type') == 'writer-ingest-interval'))
        shutdown = [line for line in (packet / 'stderr.log').read_text().splitlines()
                    if line.startswith('[shutdown] joined ')]
        require(len(shutdown) == 4 and all('routing-requires-reopen=0 ' in line and
                'retained-workspaces=0 ' in line and 'workspace-bytes=0 ' in line and
                'io-errno=0' in line for line in shutdown), 'unfinished routing work at lifecycle close')
        result['shutdown_completion'] = shutdown
        if args.raw_device:
            require(not database.exists(), 'database files escaped the raw logical root')
            verify_selected(args)
            save(packet / 'native-result.json', result)
            return result
        result['storage_after_close'] = census(database)
        retain_metadata(database, packet)
        verify_selected(args)  # Preserve the DB if any sealed input changed.
        save(packet / 'native-result.json', result)
        # Retain all non-DB artifacts. Delete exactly the unique fresh DB root
        # chosen by this controller, only after both databases verified reopen.
        require(database.parent == args.db_parent and not database.is_symlink(), 'cleanup target changed')
        shutil.rmtree(database)
        require(not database.exists(), 'DB cleanup incomplete')
        save(packet / 'cleanup.json', {'state': 'REMOVED', 'path': str(database), 'completed_utc': utc(),
                                     'inventory': result['storage_after_close']})
        return result
    except BaseException as error:
        stop_process(child, group=True)
        result.update(state='FAILED', error=str(error), evidence_retained=True,
                      wall_seconds=time.monotonic() - begin, database_root=str(database))
        save(packet / 'native-result.json', result)
        raise
    finally:
        stop_process(sampler)
        stop_process(guard)


def run_raw_arm(arm, args, packet, database, lock, observe):
    packet.mkdir()
    original = os.stat(args.raw_device)
    require((original.st_uid, original.st_gid, stat.S_IMODE(original.st_mode)) == (0, 6, 0o660),
            'raw device must begin root:disk 0660')
    state = {'state': 'RUNNING', 'started_utc': utc(), 'device': args.raw_device,
             'logical_root': str(database), 'reports': str(packet)}
    prepared = changed = False
    result = None
    try:
        before = raw_pool_lifecycle.reset_pool(packet, 'pre-run', observe, args.formatter_manifest, lock)
        prepared = True
        free = observe.CAPACITY - before['info']['data_start_bytes'] - before['allocated_bytes']
        save(packet / 'raw-headroom-before.json', {'free_bytes': free, 'minimum_free_bytes': args.minimum_free_bytes})
        require(free >= args.minimum_free_bytes, 'insufficient raw pool capacity')
        subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), args.raw_device], check=True)
        changed = True
        subprocess.run(['sudo', '-n', 'chmod', '600', args.raw_device], check=True)
        result = run_arm(arm, args, packet, database, prepared=True)
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        raise
    finally:
        try:
            if prepared:
                try:
                    raw_pool_lifecycle.reset_pool(packet, 'post-run', observe, args.formatter_manifest, lock)
                    state['pool_reset'] = 'PASS'
                    prior = json.loads((packet / 'catalog-before-post-run-reset.json').read_text())
                    require(all(name == '.' or name.split('/', 1)[0] in {'a', 'b', 'bundle'} for name in prior['nodes']),
                            'raw pool contained files outside this database lifecycle')
                    state['database_namespaces_only'] = 'PASS'
                except BaseException as error:
                    state.update(state='FAILED', pool_reset='FAILED', pool_reset_error=repr(error))
        finally:
            if changed:
                errors = []
                for command in (['sudo', '-n', 'chown', f'{original.st_uid}:{original.st_gid}', args.raw_device],
                                ['sudo', '-n', 'chmod', oct(stat.S_IMODE(original.st_mode))[2:], args.raw_device]):
                    try:
                        if subprocess.run(command).returncode:
                            errors.append(command)
                    except BaseException as error:
                        errors.append(repr(error))
                state['permission_restore'] = 'FAILED' if errors else 'PASS'
                if errors:
                    state.update(state='FAILED', permission_restore_errors=errors)
            if result is not None and state['state'] != 'FAILED' and state.get('pool_reset') == 'PASS' and state.get('permission_restore') == 'PASS':
                state['state'] = 'PASS'
            state['finished_utc'] = utc()
            save(packet / 'raw-lifecycle.json', state)
    require(state['state'] == 'PASS', 'raw cleanup or permission restoration failed')
    result['raw_lifecycle'] = state
    save(packet / 'native-result.json', result)
    return result


def validate_storage(args):
    require(args.fixture or args.raw_device == raw_pool_lifecycle.DEVICE,
            'representative Axiom runs require raw /dev/nvme2n1')
    if args.raw_device:
        require(args.raw_device == raw_pool_lifecycle.DEVICE, 'wrong raw benchmark device')
        require(args.db_parent == Path('/axiom-range-move-raw'), 'wrong raw logical root')
        require(args.formatter_manifest is not None, 'qualified raw formatter is required')
    else:
        require(args.db_parent == Path('/mnt/nvme1/axiom-range-move-db-20261105'), 'wrong fixture directory')


def main():
    def interrupted(signum, frame):
        raise InterruptedError(f'controller received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--plan-sha256', required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--db-parent', type=Path, required=True)
    parser.add_argument('--raw-device')
    parser.add_argument('--formatter-manifest', type=Path)
    parser.add_argument('--keys', type=int, required=True)
    parser.add_argument('--minimum-free-bytes', type=int, required=True)
    parser.add_argument('--timeout-seconds', type=int, required=True)
    parser.add_argument('--warmup-timeout-seconds', type=int, default=120)
    parser.add_argument('--fixture', action='store_true')
    args = parser.parse_args()
    require(args.keys == 8000000 if args.fixture else args.keys in (100000000,1000000000),
            'use the explicit fixture, 100M or 1B scope')
    minimum = 15000000000 if args.fixture else max(150000000000, args.keys * 800)
    require(args.minimum_free_bytes >= minimum, 'capacity guard is too small for this scope')
    require(args.warmup_timeout_seconds == 120 and args.timeout_seconds > 0, 'invalid deadline')
    args.out = args.out.resolve();args.db_parent = args.db_parent.resolve()
    require(args.out.is_relative_to('/mnt/nvme1/axiom-production-continuation-20261104/parallel-verification-v1'),
            'reports must stay in the performance evidence packet')
    validate_storage(args)
    require(not args.out.exists(), 'result packet already exists')
    lock = open('/mnt/nvme1/.axiom-benchmark.lock','a')
    fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
    plan = verify_selected(args)
    require(not competitors(), 'competing native work is active')
    reused = None if args.fixture else verify_reused_control(plan, args, ENVIRONMENT)
    args.out.mkdir()
    observe = None
    if args.raw_device:
        require(plan.get('storage_backend') == 'raw' and plan.get('storage_path') == args.raw_device,
                'plan does not select raw nvme2')
        require(str(args.formatter_manifest.resolve()) == plan['formatter_manifest'], 'formatter differs from plan')
        if not args.fixture:
            fixture = Path(plan['raw_fixture_status'])
            qualified = json.loads(fixture.read_text())
            require(qualified['state'] == 'PASS' and qualified['fixture'] and qualified['keys'] == 8000000 and
                    qualified['plan_sha256'] == args.plan_sha256, 'raw fixture did not qualify these exact inputs')
            for role in ('control', 'candidate'):
                for phase in ('pre-run', 'post-run'):
                    reset = json.loads((fixture.parent / role / ('raw-reset-' + phase + '.json')).read_text())
                    require(reset['state'] == 'PASS' and reset['empty_catalog_verified'], 'raw fixture reset failed')
        spec = importlib.util.spec_from_file_location('raw_observe', plan['raw_observer'])
        observe = importlib.util.module_from_spec(spec);spec.loader.exec_module(observe)
        raw_pool_lifecycle.verify_formatter(args.formatter_manifest)
    else:
        args.db_parent.mkdir(exist_ok=True)
    state = {'state':'RUNNING','keys':args.keys,'writer_operations':args.keys//2,
             'fixture':args.fixture,'started_utc':utc(),'pid':os.getpid(),'arms':{},
             'plan':str(args.plan),'plan_sha256':args.plan_sha256,
             'minimum_free_bytes':args.minimum_free_bytes}
    if reused is not None:
        state['control_reuse'] = dict(plan['reused_control'], validated_utc=utc(),
            note='Historical completed lifecycle, not a new execution. Original timestamps and evidence retained.')
    save(args.out/'status.json',state)
    try:
        for role in ('control','candidate'):
            if role == 'control' and reused is not None:
                (args.out / role).symlink_to(plan['reused_control']['packet'], target_is_directory=True)
                state['arms'][role] = reused
                save(args.out / 'control-reuse.json', state['control_reuse'])
                save(args.out / 'status.json', state)
                continue
            if not args.raw_device:
                require(shutil.disk_usage(args.db_parent).free >= args.minimum_free_bytes, 'insufficient free space')
            verify_selected(args)
            database = args.db_parent / (args.out.name+'-'+role)
            require(not database.exists(), 'database lifecycle must start empty')
            arm = {'source_root':plan['source_root'], 'binary':plan['binaries'][role], 'environment':ENVIRONMENT,
                   'verification_workers':plan['verification_protocol'][role]}
            state['active_arm']=role;save(args.out/'status.json',state)
            state['arms'][role]=(run_raw_arm(arm,args,args.out/role,database,lock,observe) if args.raw_device else
                                 run_arm(arm,args,args.out/role,database))
            save(args.out/'status.json',state)
        if reused is not None:
            require(verify_reused_control(plan, args, ENVIRONMENT) == reused, 'historical control changed during candidate')
        state['state']='PASS'
    except BaseException as error:
        state.update(state='FAILED',error=repr(error));raise
    finally:
        state['finished_utc']=utc();save(args.out/'status.json',state)

if __name__ == '__main__': main()
