#!/usr/bin/env python3
"""Two bounded, decision-specific captures in the authorized candidate load."""
import datetime
import json
from pathlib import Path
import re
import subprocess
import time

P = Path(__file__).resolve().parent
R = P.parent
S = R / 'ycsb-profiling-v31/a5b'
BINARY = Path('/mnt/ebs-archive/axiom-partition-result-alignment-v29-bin/ycsb')

def save(name, value):
    (P / name).write_text(json.dumps(value, indent=2) + '\n')

def tail(path):
    with path.open('rb') as f:
        f.seek(max(0, path.stat().st_size - 300000))
        return f.read().decode(errors='replace')

def wait_for(records, phase):
    deadline = time.monotonic() + 7200
    while time.monotonic() < deadline:
        status = json.loads((S / 'run-status.json').read_text())
        if status['state'] != 'RUNNING':
            raise RuntimeError('benchmark finished before capture')
        if (S / 'run.log').exists():
            lines = [l for l in tail(S / 'run.log').splitlines()
                     if re.match(r'\d{4}-\d\d-\d\d .* sec: \d+ operations;', l)]
            if lines:
                line = lines[-1]
                workload = '[READ:' in line
                if workload and phase == 'load':
                    raise RuntimeError('workload began before load capture')
                if workload != (phase == 'workload'):
                    time.sleep(2)
                    continue
                if int(re.search(r'sec: (\d+) operations;', line).group(1)) >= records:
                    return line
        time.sleep(5)
    raise TimeoutError('load position not reached')

def identity():
    value = json.loads((S / 'native-identity.json').read_text())
    proc = Path('/proc', str(value['native_pid']))
    assert int((proc / 'stat').read_text().rsplit(')', 1)[1].split()[19]) == value['native_start_ticks']
    assert (proc / 'exe').resolve() == BINARY
    return value, proc

def capture(label, records, question, phase='load'):
    # A watcher restart preserves successful CPU captures, including a failed
    # companion hardware command. Never silently replace the original evidence.
    previous = P / (label + '-status.json')
    if previous.exists():
        assert json.loads(previous.read_text())['state'] == 'CAPTURED'
        return
    progress = wait_for(records, phase)
    who, proc = identity()
    cgroup = (proc / 'cgroup').read_text().strip().split('::')[1].lstrip('/')
    assert (Path('/sys/fs/cgroup') / cgroup).is_dir()
    data = P / (label + '-perf.data')
    assert not data.exists()
    record = ['sudo', '-n', 'perf', 'record', '--no-buildid-mmap', '-a',
              '-e', 'cpu-clock', '-G', cgroup, '-F', '99', '--call-graph', 'fp',
              '-o', str(data), '--', 'sleep', '10']
    events = 'cycles,instructions,branches,branch-misses,cache-misses'
    stat = ['sudo', '-n', 'perf', 'stat', '-a', '-I', '1000', '-e', events,
            '-G', cgroup, '--', 'sleep', '10']
    save(label + '-decision.json', {
        'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'identity': who, 'progress': progress, 'question': question,
        'record': record, 'stat': stat,
        'coverage': 'Existing benchmark cgroup, all CPUs and newly created threads. '
                    'Decode CPU samples by native PID; hardware totals include controller/observer.',
        'actions': 'Use leaf instruction and call-chain attribution to separate record processing, route maintenance, pacing and kernel costs; pair with separately collected blocked/runnable and device profiles.',
        'limitations': 'CPU stacks are on-CPU only. Hardware events may be virtualized or unsupported; inspect counts and multiplex coverage. All profiler overhead remains in run elapsed.'})
    (P / (label + '-maps.txt')).write_text((proc / 'maps').read_text())
    started = time.monotonic()
    with (P / (label + '-perf.log')).open('w') as log, \
         (P / (label + '-hardware.txt')).open('w') as hardware:
        recording = subprocess.Popen(record, stdout=log, stderr=subprocess.STDOUT)
        counting = subprocess.Popen(stat, stdout=hardware, stderr=subprocess.STDOUT)
        rc = recording.wait()
        stat_rc = counting.wait()
    save(label + '-status.json', {
        'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'state': 'CAPTURED' if rc == 0 else 'CAPTURE_FAILED',
        'record_returncode': rc, 'stat_returncode': stat_rc,
        'seconds': time.monotonic() - started})
    if rc == 0:
        with (P / (label + '-stacks.txt')).open('w') as out, \
             (P / (label + '-decode.log')).open('w') as err:
            result = subprocess.run(['sudo', '-n', 'nice', '-n', '19', 'perf', 'script',
                '--no-inline', '-i', str(data), '-F', 'comm,pid,tid,time,ip,sym,dso'],
                stdout=out, stderr=err)
        save(label + '-decode-status.json', {'returncode': result.returncode})

if __name__ == '__main__':
    windows = [
        ('shallow',250000000,'load','Which per-record work dominates the current shallow merge pipeline?'),
        ('middle',1500000000,'load','Does per-record CPU attribution change after early geometry growth?'),
        ('deep',3000000000,'load','What consumes CPU while large multi-level merges compete with flushes?'),
        ('late',4300000000,'load','What is executing during late load/deep merge pressure?'),
        ('workload',100000000,'workload','Which remaining costs dominate point read/update workload A?')]
    for label,records,phase,question in windows:
        capture(label,records,question,phase)
        with (P/(label+'-analysis-controller.log')).open('w') as out:
            q=subprocess.run(['nice','-n','19','python3',str(P/'analyze_profile.py'),label],stdout=out,stderr=subprocess.STDOUT)
        save(label+'-analysis-status.json',{'returncode':q.returncode})
