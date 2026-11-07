#!/usr/bin/env python3
"""Run one retained YCSB plan with verified engine artifacts and pre-open guards.

The baseline argv, environment and workload file are immutable inputs. Only
binary/output/namespace paths and the pre-open configuration assertion change.
An explicitly labelled diagnostic may change record/operation counts only.
Each lifecycle starts and ends with a whole-device discard and an empty 2 TiB
pool. Load, workload and reopen belong to one run. Logs and reports stay on a
different device; no previous database namespaces are retained.
"""
import argparse
import datetime
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import signal
import stat
import subprocess
import sys
import time

import build_ycsb_verified
import raw_pool_lifecycle


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def save(path, value):
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(value, indent=2) + '\n')
    tmp.replace(path)


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_properties(argv, changes):
    found = set()
    result = []
    for arg in argv:
        key, sep, value = arg.partition('=')
        if sep and key in changes:
            if key in found:
                raise ValueError('duplicate property: ' + key)
            result.append(key + '=' + str(changes[key]))
            found.add(key)
        else:
            result.append(arg)
    for key in changes.keys() - found:
        result.extend(['-p', key + '=' + str(changes[key])])
    return result


def check_counters(text):
    failures = re.findall(r'\[axiom-ycsb-read-failures\] not_found=(\d+) get_error=(\d+) decode_error=(\d+)', text)
    if not failures or any(row != ('0', '0', '0') for row in failures):
        raise RuntimeError('missing or nonzero read-failure counters: ' + repr(failures))
    if re.search(r'FATAL:|terminate called|Assertion .*failed|Segmentation fault', text):
        raise RuntimeError('fatal native error in run log')


def run_native(packet, argv, env, observe, prefix=''):
    started = time.monotonic()
    child = None
    with (packet / (prefix + 'run.log')).open('x') as log, (packet / (prefix + 'resources.jsonl')).open('x') as metrics:
        try:
            child = subprocess.Popen(argv, env=env, cwd=packet, stdout=log, stderr=subprocess.STDOUT)
            ident = observe.process_sample(child.pid)
            save(packet / (prefix + 'native-identity.json'), {'native_pid': child.pid, 'native_start_ticks': ident['start_ticks']})
            while True:
                done, status, usage = os.wait4(child.pid, os.WNOHANG)
                if done:
                    child.returncode = os.waitstatus_to_exitcode(status)
                    break
                if time.time() - (packet / (prefix + 'run.log')).stat().st_mtime > 600:
                    raise TimeoutError('native produced no log progress for 600 seconds')
                try:
                    row = observe.process_sample(child.pid)
                    if row['start_ticks'] != ident['start_ticks']:
                        raise RuntimeError('native process identity changed')
                    metrics.write(json.dumps(row, separators=(',', ':')) + '\n')
                    metrics.flush()
                except (FileNotFoundError, ProcessLookupError, PermissionError):
                    pass
                time.sleep(1)
        except BaseException:
            if child is not None and child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()
            raise
    result = {'returncode': child.returncode, 'elapsed_seconds': time.monotonic() - started,
              'user_seconds': usage.ru_utime, 'system_seconds': usage.ru_stime, 'peak_rss_kib': usage.ru_maxrss}
    save(packet / (prefix + 'native-result.json'), result)
    (packet / (prefix + 'time.log')).write_text(f'Maximum resident set size (kbytes): {usage.ru_maxrss}\nExit status: {child.returncode}\n')
    if child.returncode:
        raise RuntimeError(f'native exited {child.returncode}')


def idle_catalog(observe):
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        try:
            return observe.catalog()
        except AssertionError:
            time.sleep(0.05)
    raise TimeoutError('raw catalog never became idle for inspection')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--baseline-plan', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--namespace', required=True)
    parser.add_argument('--unit', required=True)
    parser.add_argument('--formatter-manifest', type=Path, required=True)
    parser.add_argument('--support-root', type=Path, default=Path('/mnt/nvme1/axiom-pressure-service.20261020'))
    parser.add_argument('--lock', type=Path, default=Path('/mnt/nvme1/.axiom-benchmark.lock'))
    parser.add_argument('--diagnostic-load-records', type=int)
    args = parser.parse_args()
    if not re.fullmatch(r'axiom-[A-Za-z0-9._-]+', args.namespace):
        parser.error('namespace must be an explicit axiom-* child name')
    if args.diagnostic_load_records is not None and args.diagnostic_load_records <= 0:
        parser.error('diagnostic record count must be positive')
    packet = args.out.resolve()
    packet.mkdir(parents=True, exist_ok=False)
    observe = load_module('verified_observe', args.support_root / 'run_relational_durable_v22.py')
    summarize = load_module('verified_summarize', args.support_root / 'summarize_results.py')
    lock = args.lock.open('a')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    active = subprocess.check_output(['systemctl', '--user', 'show', args.unit, '-p', 'MainPID', '--value'], text=True).strip()
    if not active.isdigit() or int(active) == 0:
        raise RuntimeError('run must belong to the named active systemd service')
    if Path('/proc/self/cgroup').read_text() != Path('/proc', active, 'cgroup').read_text():
        raise RuntimeError('controller is outside the named service cgroup')
    state = {'state': 'RUNNING', 'unit': args.unit, 'service_pid': int(active), 'controller_pid': os.getpid(), 'started_utc': utc()}
    def tracked(**fields):
        with (packet / 'tracked-service.status').open('a') as stream:
            for key, value in fields.items():
                stream.write(f'{key}={value}\n')
    tracked(**state, result_dir=packet, service_scope='user')
    save(packet / 'run-status.json', state)
    original = os.stat(observe.DEVICE)
    changed = False
    pool_prepared = False
    completed_metrics = None
    try:
        build_ycsb_verified.verify(args.build.resolve())
        manifest = json.loads((args.build / 'build-manifest.json').read_text())
        binary = Path(manifest['binaries']['ycsb']['path'])
        raw_pool_lifecycle.verify_formatter(args.formatter_manifest)
        baseline = json.loads(args.baseline_plan.read_text())
        props = packet / 'workload.properties'
        props.write_bytes((args.baseline_plan.parent / 'workload.properties').read_bytes())
        if digest(props) != baseline['properties_sha256']:
            raise RuntimeError('baseline workload properties digest mismatch')
        argv = [str(binary) if index == 0 else str(props) if value == str(args.baseline_plan.parent / 'workload.properties') else value
                for index, value in enumerate(baseline['argv'])]
        changes = {'axiom.dbpath': str(packet / 'logical-db'), 'axiom.storage_namespace': args.namespace,
                   'axiom.expected_configuration': baseline['expected_configuration']}
        if args.diagnostic_load_records is not None:
            changes.update(recordcount=args.diagnostic_load_records, operationcount=1)
        argv = replace_properties(argv, changes)
        plan = {**baseline, 'argv': argv, 'namespace': args.namespace, 'packet': str(packet),
                'baseline_plan': str(args.baseline_plan), 'build_manifest': str(args.build / 'build-manifest.json'),
                'build_manifest_sha256': digest(args.build / 'build-manifest.json'), 'binary_sha256': digest(binary),
                'records': args.diagnostic_load_records or baseline['records'],
                'operations': 1 if args.diagnostic_load_records else baseline['operations'],
                'storage_lifecycle': 'whole-physical-device-discard-before-and-after; empty validated 2 TiB pool',
                'formatter_manifest': str(args.formatter_manifest.resolve()),
                'formatter_manifest_sha256': digest(args.formatter_manifest),
                'kind': 'diagnostic-load' if args.diagnostic_load_records else 'representative', 'state': 'PREPARED'}
        save(packet / 'plan.json', plan)
        env = {key: value for key, value in os.environ.items()
               if not key.startswith('AXIOM_') and key not in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
        env.update(plan['environment'])
        env.update(TZ='UTC', LC_ALL='C', TMPDIR='/mnt/nvme1')
        save(packet / 'environment.json', plan['environment'])
        save(packet / 'command.json', argv)
        if (original.st_uid, stat.S_IMODE(original.st_mode)) != (0, 0o660):
            raise RuntimeError('raw device ownership/mode differs')
        state['phase'] = 'pre-run-reset'
        save(packet / 'run-status.json', state)
        before = raw_pool_lifecycle.reset_pool(packet, 'pre-run', observe, args.formatter_manifest, lock)
        pool_prepared = True
        save(packet / 'catalog-before.json', before)
        subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), observe.DEVICE], check=True)
        changed = True
        subprocess.run(['sudo', '-n', 'chmod', '600', observe.DEVICE], check=True)
        free = observe.CAPACITY - before['info']['data_start_bytes'] - before['allocated_bytes']
        save(packet / 'headroom-before.json', {'free_bytes': free, **plan['headroom']})
        if free < plan['headroom']['minimum_free_bytes']:
            raise RuntimeError('insufficient raw pool headroom')
        state['phase'] = 'load-and-run'
        save(packet / 'run-status.json', state)
        run_native(packet, argv, env, observe)
        metrics = summarize.kv(packet)
        if metrics['exit_status'] != 0 or metrics['errors']:
            raise RuntimeError('measurement reports native errors')
        if metrics['phases']['load']['operations'] != plan['records'] or metrics['phases']['run']['operations'] != plan['operations']:
            raise RuntimeError('completed operation count differs from plan')
        if metrics['effective_configuration'] != plan['expected_configuration']:
            raise RuntimeError('effective configuration differs from baseline')
        check_counters((packet / 'run.log').read_text())
        metrics['configuration_matches_baseline'] = True
        save(packet / 'measurement.json', metrics)
        state['phase'] = 'reopen'
        save(packet / 'run-status.json', state)
        reopen = replace_properties([arg for arg in argv if arg != '-load'],
                    {'operationcount': 10000, 'readproportion': 1, 'updateproportion': 0,
                     'insertproportion': 0, 'scanproportion': 0, 'readmodifywriteproportion': 0,
                     'requestdistribution': 'uniform'})
        run_native(packet, reopen, env, observe, 'reopen-')
        reopen_text = (packet / 'reopen-run.log').read_text()
        check_counters(reopen_text)
        if 'Run operations(ops): 10000' not in reopen_text:
            raise RuntimeError('reopen did not complete 10000 reads')
        metrics['reopen'] = 'PASS'
        state['phase'] = 'post-run-reset'
        metrics.update(kind=plan['kind'])
        completed_metrics = metrics
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        raise
    finally:
        try:
            if pool_prepared:
                state['phase'] = 'post-run-reset'
                try:
                    save(packet / 'run-status.json', state)
                except BaseException as error:
                    state.update(state='FAILED', cleanup_status_error=repr(error))
                try:
                    empty = raw_pool_lifecycle.reset_pool(packet, 'post-run', observe, args.formatter_manifest, lock)
                    save(packet / 'catalog-empty-after.json', empty)
                    prior = packet / 'catalog-before-post-run-reset.json'
                    if prior.exists():
                        save(packet / 'catalog-after.json', json.loads(prior.read_text()))
                    state['pool_reset'] = 'PASS'
                except BaseException as error:
                    state.update(state='FAILED', pool_reset='FAILED', pool_reset_error=repr(error))
        finally:
            # Evidence I/O failure must never bypass device permission recovery.
            if changed:
                restoration_errors = []
                for command in (['sudo', '-n', 'chown', f'{original.st_uid}:{original.st_gid}', observe.DEVICE],
                                ['sudo', '-n', 'chmod', oct(stat.S_IMODE(original.st_mode))[2:], observe.DEVICE]):
                    try:
                        rc = subprocess.run(command).returncode
                        if rc:
                            restoration_errors.append({'command': command, 'returncode': rc})
                    except BaseException as error:
                        restoration_errors.append({'command': command, 'error': repr(error)})
                state['permission_restore'] = 'FAILED' if restoration_errors else 'PASS'
                if restoration_errors:
                    state.update(state='FAILED', permission_restore_errors=restoration_errors)
        if (completed_metrics is not None and state['state'] != 'FAILED'
                and state.get('pool_reset') == 'PASS' and state.get('permission_restore') == 'PASS'):
            state['state'] = 'PASS'
        if completed_metrics is not None:
            completed_metrics['state'] = state['state']
            completed_metrics['cleanup'] = state.get('pool_reset', 'NOT_RUN')
            completed_metrics['permission_restore'] = state.get('permission_restore')
            save(packet / 'summary.json', completed_metrics)
        if state['state'] == 'PASS':
            state['phase'] = 'complete'
        state['finished_utc'] = utc()
        save(packet / 'run-status.json', state)
        tracked(state='EXITED' if state['state'] == 'PASS' else 'FAILED', finished_utc=state['finished_utc'])
        print(json.dumps(state), flush=True)
    if state['state'] != 'PASS':
        raise RuntimeError('run did not complete successfully')


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, lambda sig, frame: (_ for _ in ()).throw(InterruptedError(f'signal {sig}')))
    main()
