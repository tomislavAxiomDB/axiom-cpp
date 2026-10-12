#!/usr/bin/env python3
"""Resume only a RocksDB arm that failed before Open from a missing parent.

Preserve the completed Axiom arm, original calibration and all failed evidence.
No engine settings, native binaries, database paths or raw storage are changed.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import signal
import subprocess

from run_semantic_comparison import (capacity, digest, identity_idle, output,
    prepare_filesystem_parent, require, save, utc, verify_packet)
from snapshot_profile import check_service, environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', required=True, type=Path)
    parser.add_argument('--unit', required=True)
    args = parser.parse_args(); root = args.packet.resolve()
    spec, _ = verify_packet(root)
    prior = json.loads((root / 'comparison.json').read_text())
    require(prior['state'] == 'FAILED' and prior['active_step'] == 'rocksdb', 'wrong predecessor')
    require(prior['steps'][-1]['name'] == 'rocksdb' and prior['steps'][-1]['returncode'] == 1, 'native failure identity')
    rows = [json.loads(line) for line in (root / 'rocksdb.jsonl').read_text().splitlines()]
    require([row['event'] for row in rows] == ['config', 'failure'], 'native work already occurred')
    require('While mkdir if missing: ' + str(root / 'rocksdb/db') + ': No such file or directory'
            in rows[-1]['message'], 'not the missing-parent setup failure')
    require(json.loads((root / 'axiom-validation.json').read_text())['status'] == 'PASS', 'Axiom arm incomplete')
    require('SUSPECT' not in (root / 'calibration-before.log').read_text() and
            'FIOCAL ' in (root / 'calibration-before.log').read_text(), 'pre-calibration invalid')
    require(not (root / 'comparison-resumed.json').exists(), 'setup continuation already attempted')
    state = {'state': 'RUNNING', 'started_utc': utc(), 'unit': args.unit, 'service_pid': os.getpid(),
             'workload': spec['workload'], 'steps': [], 'prior_comparison_sha256': digest(root / 'comparison.json'),
             'axiom_output_sha256': digest(root / 'axiom.jsonl'),
             'precalibration_sha256': digest(root / 'calibration-before.log'),
             'resume_reason': 'Create missing filesystem parent before first RocksDB measurement'}
    process = None

    def tracked(status):
        (root / 'tracked-service-resumed.status').write_text(
            f'state={status}\nunit={args.unit}\nservice_scope=user\nstarted_utc={state["started_utc"]}\n'
            f'service_pid={os.getpid()}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked continuation received signal {signum}')

    def run(name, command, env, native=False):
        nonlocal process
        step = {'name': name, 'command': command, 'started_utc': utc()}
        state['steps'].append(step); state['active_step'] = name
        with (root / (name + '.log')).open('x') as log, (root / (name + '.jsonl')).open('x') as data:
            process = subprocess.Popen(command, env=env, stdout=data if native else log, stderr=log)
            step.update(pid=process.pid, start_ticks=Path(f'/proc/{process.pid}/stat').read_text().rsplit(')', 1)[1].split()[19])
            save(root / 'comparison-resumed.json', state)
            step['returncode'] = process.wait(); step['finished_utc'] = utc()
        save(root / 'comparison-resumed.json', state)
        require(step['returncode'] == 0, name + ' failed')

    signal.signal(signal.SIGTERM, interrupted); signal.signal(signal.SIGINT, interrupted)
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            check_service(args.unit)
            require(output('systemctl', '--user', 'show', args.unit, '-p', 'MainPID', '--value') == str(os.getpid()), 'untracked main PID')
            require(output('systemctl', '--user', 'show', prior['unit'], '-p', 'MainPID', '--value') == '0', 'prior service alive')
            for step in prior['steps']:
                require(not Path('/proc', str(step['pid'])).exists(), 'prior child alive')
            identity_idle(spec); require(capacity(root)['ready'], 'insufficient filesystem headroom')
            tracked('RUNNING'); save(root / 'comparison-resumed.json', state)
            prepare_filesystem_parent(root)
            run('rocksdb-resumed', spec['commands']['rocksdb'], environment('rocksdb'), True)
            validator = __import__('validate_' + spec['workload']).validate
            save(root / 'rocksdb-resumed-validation.json', validator(root / 'rocksdb-resumed.jsonl'))
            calibration = {**os.environ, **spec['filesystem_calibration'], 'DEV_FILE': str(root / 'device-calibration.bin')}
            run('calibration-after-resumed', ['bash', str(root / 'fiocal.sh'), 'semantic-after'], calibration)
            log = (root / 'calibration-after-resumed.log').read_text()
            require('FIOCAL ' in log and 'SUSPECT' not in log, 'post-calibration invalid')
            state['state'] = 'PASS'
        except BaseException as error:
            state.update(state='STOPPED' if isinstance(error, InterruptedError) else 'FAILED', failure=str(error)); raise
        finally:
            if process is not None and process.poll() is None:
                process.wait()
            state['finished_utc'] = utc(); save(root / 'comparison-resumed.json', state); tracked('EXITED')


if __name__ == '__main__':
    main()
