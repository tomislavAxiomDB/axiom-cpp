#!/usr/bin/env python3
"""Run a qualified, existing 1B keyspace through the production scale stages.

No automatic retry, pool reset or machine power operation. The caller must
provide a new-boot preflight with an independently established initial keyspace.
Failure preserves the database and publishes evidence for collection.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import math
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tarfile
import time

from production_scale_protocol import GrowthProgress, properties, require, run_campaign, stage_args, timed_progress


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def write_json(path, value):
    path = Path(path)
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def catalog_digest(catalog):
    return hashlib.sha256(json.dumps(catalog, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def require_no_shutdown_timer(run=subprocess.run, scheduled=Path('/run/systemd/shutdown/scheduled')):
    """Check only; cancellation is a separate explicit preflight step."""
    require(not scheduled.exists(), 'an OS shutdown is still scheduled')
    for unit in ('axiom-machine-budget-20261107.timer', 'axiom-machine-budget-20261107.service'):
        result = run(['systemctl', 'show', unit, '-p', 'LoadState', '-p', 'ActiveState',
                      '-p', 'UnitFileState', '-p', 'MainPID'], capture_output=True, text=True, timeout=10)
        fields = dict(line.split('=', 1) for line in result.stdout.splitlines() if '=' in line)
        require(result.returncode in (0, 1, 4) and fields.get('LoadState') is not None,
                'cannot verify shutdown timer state: ' + unit)
        require(fields['LoadState'] == 'not-found' or
                (fields.get('ActiveState') in ('inactive', 'failed') and
                 fields.get('MainPID', '0') == '0' and
                 fields.get('UnitFileState') not in ('enabled', 'enabled-runtime', 'linked', 'linked-runtime')),
                'old machine-shutdown automation remains enabled: ' + unit)


def validate_preflight(plan, receipt, boot_id, binary_sha, catalog, *, records=1_000_000_000):
    require(plan.get('machine_shutdown_allowed') is False, 'machine shutdown must be forbidden')
    require(receipt.get('state') == 'PASS' and receipt.get('boot_id') == boot_id,
            'missing preflight for this boot')
    expected = properties(plan['argv'])
    require(receipt.get('shutdown_cancellation_verified') is True, 'shutdown cancellation unverified')
    require(receipt.get('binary_sha256') == binary_sha and receipt.get('records') == records,
            'initial keyspace/binary qualification differs')
    require(receipt.get('namespace') == expected['axiom.storage_namespace'], 'namespace differs')
    require(receipt.get('keyspace_state') == 'KNOWN_CONTIGUOUS' and
            receipt.get('catalog_sha256') == catalog_digest(catalog), 'unknown or changed initial database')
    require(receipt.get('serial') == plan['serial'] and
            receipt.get('physical_bytes') == plan['physical_bytes'] and
            receipt.get('pool_bytes') == plan['pool_bytes'], 'preflight device identity differs')
    require(plan['pool_bytes'] == 2_199_023_255_552 and
            expected.get('axiom.storage_backend') == 'raw' and
            expected.get('axiom.storage_path') == '/dev/nvme2n1', 'representative storage profile differs')


def validate_resume(plan, receipt, prior, previous_plan, growth):
    """A stopped, fixed-keyspace A stage may resume the completed growth keyspace.

    Evidence files are hash checked by the caller. A partial growth stage never
    supplies a usable keyspace. The original wall deadline is not reset.
    """
    records = growth.get('records_after')
    complete = growth.get('growth', {})
    require(type(records) is int and records > 0 and complete.get('valid') is True and
            complete.get('records_after') == records and
            complete.get('completed') == records - growth.get('records_before', records),
            'resume requires completed growth evidence')
    require(prior.get('state') == 'FAILED' and
            prior.get('error') == "RuntimeError('controller interrupted by signal 15')" and
            prior.get('phase') == 'a-final-' + str(records // 1_000_000_000) + 'b' and
            prior.get('records_before') == records and
            growth in prior.get('completed_stages', []) and prior.get('database_preserved') is True,
            'previous run was not interrupted during fixed-keyspace A')
    require(prior.get('unit') == receipt.get('previous_unit') == previous_plan.get('unit') and
            prior.get('controller_pid') == receipt.get('previous_controller_pid') and
            prior.get('controller_start_ticks') == receipt.get('previous_controller_start_ticks') and
            plan.get('unit') != prior.get('unit'), 'previous run identity differs')
    require(plan.get('campaign_end_unix') == prior.get('campaign_end_unix') and
            plan.get('workload_deadline_utc') == previous_plan.get('workload_deadline_utc'),
            'resume extended original workload budget')
    before, after = properties(previous_plan['argv']), properties(plan['argv'])
    allowed = {'axiom.dbpath', 'phase.output'}
    require(before.keys() == after.keys() and
            all(k in allowed or after[k] == v for k, v in before.items()) and
            plan.get('environment') == previous_plan.get('environment') and
            plan.get('expected_configuration') == previous_plan.get('expected_configuration') and
            all(plan.get(k) == previous_plan.get(k) for k in ('serial', 'physical_bytes', 'pool_bytes', 'boot_id')),
            'resume changed database identity or configuration')
    require(receipt.get('records') == plan.get('records') == records and
            plan.get('resume_profile') == 'M0', 'resume keyspace or mixed profile differs')
    return records


def run_resumed_mixed(run_stage, records, remaining_seconds):
    require(remaining_seconds() > 0, 'original workload budget expired')
    run_stage(records, 'mixed-handoff-verify', verify=True)
    seconds = math.floor(remaining_seconds())
    require(seconds > 0, 'original workload budget expired during handoff')
    run_stage(records, 'mixed-final-' + str(records // 1_000_000_000) + 'b', seconds=seconds, profile='M0')
    run_stage(records, 'final-reopen', verify=True)
    return records


def validate_profile(plan, baseline, bundle):
    old, new = properties(baseline), properties(plan['argv'])
    allowed = {'axiom.dbpath', 'axiom.storage_namespace', 'phase.schedule', 'phase.insert_budget', 'phase.output'}
    require(all(k in allowed or new.get(k) == v for k, v in old.items()) and
            not (new.keys() - old.keys() - allowed), 'engine/workload profile drift')
    def flags(argv):
        result, i = {}, 1
        while i < len(argv):
            flag = argv[i]
            if flag in ('-load', '-run', '-s'):
                i += 1
                continue
            require(flag in ('-p', '-P', '-threads', '-db') and i + 1 < len(argv), 'unexpected argument')
            if flag != '-p':
                require(flag not in result, 'duplicate option: ' + flag)
                result[flag] = argv[i + 1]
            i += 2
        return result
    prior, current = flags(baseline), flags(plan['argv'])
    require(current.get('-db') == prior.get('-db') == 'axiom' and
            current.get('-threads') == prior.get('-threads') == '96', 'adapter or caller count differs')
    require(plan['argv'][0] == str(bundle / 'bin/ycsb') and
            current.get('-P') == str(bundle / 'workload.properties'), 'unsealed binary/property file')
    require(plan.get('hold_seconds') == 10800 and plan.get('total_wall_seconds') == 86400,
            'production stage durations differ')


class NativeStages:
    def __init__(self, plan, output, env, save, workload_deadline):
        self.plan, self.output, self.env, self.save = plan, Path(output), env, save
        self.workload_deadline = workload_deadline
        self.child = None
        self.peak_rss_kib = 0

    def abort_child(self):
        # This is the child owned by this controller, never a replacement run.
        if self.child is not None and self.child.poll() is None:
            os.killpg(self.child.pid, signal.SIGTERM)
            try:
                self.child.wait(timeout=30)
            except subprocess.TimeoutExpired:
                os.killpg(self.child.pid, signal.SIGKILL)
                self.child.wait()
        self.child = None

    def run_native(self, argv, label, limit, growth):
        write_json(self.output / (label + '-command.json'), argv)
        start = time.monotonic()
        with (self.output / (label + '.log')).open('x') as log, \
                (self.output / (label + '-resources.jsonl')).open('x') as resources:
            self.child = subprocess.Popen(argv, cwd=self.output, env=self.env, stdout=log,
                                          stderr=subprocess.STDOUT, start_new_session=True)
            pid = self.child.pid
            ticks = Path('/proc', str(pid), 'stat').read_text().rsplit(')', 1)[1].split()[19]
            self.save(phase=label, worker_pid=pid, worker_start_ticks=ticks)
            try:
                while self.child.poll() is None:
                    now = time.monotonic()
                    require(now - start < limit and now < self.workload_deadline,
                            label + ' reached workload time limit')
                    stat = os.statvfs(self.output)
                    require(stat.f_bavail * stat.f_frsize > 2 * 1024**3,
                            'artifact filesystem has less than 2 GiB free')
                    try:
                        p = Path('/proc', str(pid))
                        status = (p / 'status').read_text()
                        rss = re.search(r'^VmRSS:\s+(\d+)', status, re.M)
                        if rss:
                            self.peak_rss_kib = max(self.peak_rss_kib, int(rss[1]))
                        resources.write(json.dumps(dict(utc=utc(), pid=pid, start_ticks=ticks,
                            status=status, io=(p / 'io').read_text(),
                            device_stat=Path('/sys/class/block/nvme2n1/stat').read_text().split())) + '\n')
                        resources.flush()
                    except (FileNotFoundError, ProcessLookupError):
                        pass
                    progress = None
                    if growth:
                        progress = growth.read(self.output / (label + '-growth.jsonl'))
                    else:
                        path = self.output / (label + '-phases.jsonl')
                        if path.exists():
                            with path.open('rb') as stream:
                                stream.seek(max(0, path.stat().st_size - 128 * 1024))
                                lines = stream.read().splitlines()
                            for line in reversed(lines):
                                try:
                                    row = json.loads(line)
                                except ValueError:
                                    continue
                                if row.get('event') in ('run_sample', 'run_final'):
                                    progress = timed_progress(row)
                                    break
                    self.save(progress=progress, peak_rss_kib=self.peak_rss_kib)
                    try:
                        self.child.wait(timeout=min(10, max(0.01, self.workload_deadline - time.monotonic())))
                    except subprocess.TimeoutExpired:
                        pass
                code = self.child.returncode
                self.child = None
                require(code == 0, label + ' process exited ' + str(code))
            except BaseException:
                self.abort_child()
                raise
        return time.monotonic() - start

    def __call__(self, records, label, *, seconds=None, inserts=0, verify=False, profile='A'):
        self.save(stage=label, records_before=records, progress=None)
        args = stage_args(self.plan['argv'], records, label, self.output,
                          seconds=seconds, inserts=inserts, verify=verify, profile=profile)
        clients = int(properties(args)['runthreadcount'])
        growth = GrowthProgress(records, inserts, clients) if inserts else None
        elapsed = self.run_native(args, label, seconds + 3600 if seconds else 3 * 3600, growth)
        counters, storage, configs, reads = {}, None, [], False
        with (self.output / (label + '.log')).open(errors='replace') as stream:
            for line in stream:
                if line.startswith('AXIOM_CONFIG '):
                    configs.append(line.strip())
                errors = re.search(r'\[axiom-ycsb-read-failures\] not_found=(\d+) get_error=(\d+) decode_error=(\d+)', line)
                if errors:
                    require(errors.groups() == ('0', '0', '0'), 'native read failures')
                    reads = True
                require(not re.search(r'FATAL:|terminate called|Assertion .*failed|Segmentation fault', line),
                        'fatal native log error')
                for op, count in re.findall(r'\[([A-Z-]+): Count=(\d+)', line):
                    require(not op.endswith('-FAILED') or int(count) == 0, 'failed ' + op)
                    counters[op] = int(count)
                if line.startswith('[axiom-storage] phase=settled '):
                    storage = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', line)}
        require(reads and configs and all(c == self.plan['expected_configuration'] for c in configs),
                'missing final counters or changed effective configuration')
        require(storage is not None, 'missing raw storage measurements')
        summary = dict(label=label, records_before=records, elapsed_seconds=elapsed,
                       counters=counters, storage=storage)
        if growth:
            growth.read(self.output / (label + '-growth.jsonl'), final=True)
            require(not any(counters.values()), 'unexpected ordinary-driver operation in growth')
            summary.update(growth=growth.complete, records_after=records + inserts,
                           counters={'INSERT': growth.completed})
        elif seconds is not None:
            events = {}
            with (self.output / (label + '-phases.jsonl')).open() as stream:
                for line in stream:
                    row = json.loads(line)
                    if row['event'] in ('complete', 'reopen_final', 'run_epoch', 'run_final'):
                        require(row['event'] not in events, 'duplicate timed-stage event')
                        events[row['event']] = row
            complete = events.get('complete', {})
            require(complete.get('valid') is True and complete.get('call_counts_match') is True,
                    'invalid timed-stage completion')
            require(complete.get('scheduled_us') == seconds * 1000000 and
                    complete.get('run_us', 0) >= seconds * 1000000, 'short timed stage')
            require('reopen_final' in events and not events['reopen_final']['slots'][0]['calls'],
                    'timed resume unexpectedly loaded records')
            require(complete.get('acknowledged_last_key') == records - 1, 'timed stage changed keyspace')
            require('run_epoch' in events and 'run_final' in events, 'missing timed-stage measurements')
            progress = timed_progress(events['run_final'])
            require(not progress['calls'].get('INSERT', 0), 'fixed-keyspace stage inserted records')
            summary.update(profile=profile, progress=progress)
            summary.update(events)
        else:
            require(counters.get('READ') == 10000 and
                    not any(v for k, v in counters.items() if k != 'READ'), 'reopen read count mismatch')
        write_json(self.output / (label + '-summary.json'), summary)
        self.save(completed_stage=summary)
        return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bundle', type=Path, required=True)
    parser.add_argument('--preflight', type=Path, required=True)
    parser.add_argument('--resume-mixed', action='store_true')
    args = parser.parse_args()
    bundle = args.bundle.resolve()
    root, output = bundle.parent, bundle.parent / 'results'
    plan = json.loads((bundle / 'plan.json').read_text())
    output.mkdir(exist_ok=False)
    state = dict(state='RUNNING', phase='preflight', started_utc=utc(),
                 controller_pid=os.getpid(), unit=plan['unit'], parent_production_complete=False,
                 machine_shutdown_allowed=False)
    def save(**fields):
        completed = fields.pop('completed_stage', None)
        if completed:
            state.setdefault('completed_stages', []).append(completed)
        state.update(fields, updated_utc=utc())
        write_json(output / 'status.json', state)
    def interrupted(sig, frame):
        raise RuntimeError('controller interrupted by signal ' + str(sig))
    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    sys.path.insert(0, str(bundle / 'tools'))
    import raw_pool_lifecycle as raw
    import observe
    stages, lock, permission_changed = None, None, False
    tracked = output / 'tracked-service.status'
    tracked.write_text('state=RUNNING\nunit=' + plan['unit'] + '\nservice_pid=' + str(os.getpid()) +
                       '\nstarted_utc=' + datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ') +
                       '\nresult_dir=' + str(output) + '\nservice_scope=user\n')
    save(controller_start_ticks=Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19])
    try:
        lock = raw.LOCK_PATH.open('a')
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        manifest = json.loads((bundle / 'manifest.json').read_text())
        for rel, sha in manifest['files'].items():
            require(digest(bundle / rel) == sha, 'bundle seal differs: ' + rel)
        require_no_shutdown_timer()
        baseline = json.loads((bundle / 'provenance/baseline-command.json').read_text())
        validate_profile(plan, baseline, bundle)
        new = properties(plan['argv'])
        require(digest(bundle / 'workload.properties') == digest(bundle / 'provenance/baseline-workload.properties'),
                'workload property file differs')
        require(plan['environment'] == json.loads((bundle / 'provenance/baseline-environment.json').read_text()),
                'environment drift')
        raw.check_device(output, observe, [bundle])
        subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), raw.DEVICE], check=True)
        permission_changed = True
        subprocess.run(['sudo', '-n', 'chmod', '600', raw.DEVICE], check=True)
        catalog = observe.catalog()
        receipt = json.loads(args.preflight.read_text())
        records = 1_000_000_000
        if args.resume_mixed:
            evidence = {}
            for name in ('previous_status', 'previous_plan', 'growth_summary'):
                path = Path(receipt[name + '_path'])
                require(digest(path) == receipt[name + '_sha256'], 'resume evidence changed: ' + name)
                evidence[name] = json.loads(path.read_text())
            records = validate_resume(plan, receipt, evidence['previous_status'],
                                      evidence['previous_plan'], evidence['growth_summary'])
            unit = receipt['previous_unit']
            result = subprocess.run(['systemctl', '--user', 'show', unit, '-p', 'MainPID', '-p', 'ActiveState'],
                                    capture_output=True, text=True, timeout=10)
            fields = dict(line.split('=', 1) for line in result.stdout.splitlines() if '=' in line)
            require(result.returncode in (0, 1, 4) and fields.get('MainPID') == '0' and
                    fields.get('ActiveState') in ('inactive', 'failed'), 'previous controller is still active')
        validate_preflight(plan, receipt, Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
                           digest(bundle / 'bin/ycsb'), catalog, records=records)
        proof = Path(receipt['keyspace_evidence_path'])
        require(proof.is_file() and digest(proof) == receipt['keyspace_evidence_sha256'],
                'initial keyspace evidence changed')
        namespace = new['axiom.storage_namespace']
        require(any(k == namespace or k.startswith(namespace + '/') for k in catalog['nodes']),
                'initial namespace missing')
        write_json(output / 'preflight.json', receipt)
        write_json(output / 'catalog-at-start.json', catalog)
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
        env.update(plan['environment'], LD_LIBRARY_PATH=str(bundle / 'lib'), TZ='UTC', LC_ALL='C', TMPDIR=str(root))
        now = time.monotonic()
        deadline_utc = datetime.datetime.fromisoformat(plan['workload_deadline_utc'].replace('Z', '+00:00'))
        absolute_limit = now + (deadline_utc - datetime.datetime.now(datetime.timezone.utc)).total_seconds()
        campaign_end_unix = plan['campaign_end_unix'] if args.resume_mixed else time.time() + plan['total_wall_seconds']
        campaign_end = now + (campaign_end_unix - time.time())
        # Existing stage open/close allowance is bounded by the absolute workload deadline.
        require(absolute_limit > campaign_end, 'insufficient remaining original workload budget')
        stages = NativeStages(plan, output, env, save, absolute_limit)
        def decision(value):
            write_json(output / '10b-capacity-decision.json', value)
            save(capacity_decision=value)
        save(same_database_lifecycle=True, bundle_seals='PASS', campaign_end_unix=campaign_end_unix,
             resumed_mixed=args.resume_mixed)
        if args.resume_mixed:
            records = run_resumed_mixed(stages, records, lambda: campaign_end - time.monotonic())
        else:
            records = run_campaign(stages, decision, lambda: campaign_end - time.monotonic(),
                                   hold_seconds=plan['hold_seconds'])
        save(state='PASS', phase='complete', final_records=records, growth_campaign_completed=not args.resume_mixed,
             mixed_campaign_completed=args.resume_mixed,
             database_preserved=True)
    except BaseException as error:
        save(state='FAILED', error=repr(error), growth_campaign_completed=False, database_preserved=True)
    finally:
        if stages:
            stages.abort_child()
        if permission_changed:
            owner = subprocess.run(['sudo', '-n', 'chown', '0:6', raw.DEVICE]).returncode
            mode = subprocess.run(['sudo', '-n', 'chmod', '660', raw.DEVICE]).returncode
            if owner or mode:
                save(state='FAILED', permission_restore='FAILED')
            else:
                save(permission_restore='root:disk 0660')
        save(finished_utc=utc())
        with tracked.open('a') as stream:
            stream.write('state=' + state['state'] + '\n')
        if lock:
            lock.close()
        archive = root / 'production-evidence.tar.gz'
        with tarfile.open(archive, 'w:gz', compresslevel=1) as tar:
            tar.add(output, arcname='results')
            tar.add(bundle, arcname='bundle')
        write_json(root / 'collection-ready.json', dict(state='READY_FOR_COLLECTION', result=state['state'],
            archive=str(archive), sha256=digest(archive), bytes=archive.stat().st_size, utc=utc(),
            shutdown_after_verified_local_copy=False, machine_shutdown_allowed=False))
    return 0 if state['state'] == 'PASS' else 1


if __name__ == '__main__':
    sys.exit(main())
