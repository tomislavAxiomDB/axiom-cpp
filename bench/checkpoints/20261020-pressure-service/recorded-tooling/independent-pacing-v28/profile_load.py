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
S = R / 'ycsb-independent-pacing-v28/a5b'
BINARY = Path('/mnt/ebs-archive/axiom-independent-pacing-v28-bin/ycsb')

def save(name, value):
    (P / name).write_text(json.dumps(value, indent=2) + '\n')

def tail(path):
    with path.open('rb') as f:
        f.seek(max(0, path.stat().st_size - 300000))
        return f.read().decode(errors='replace')

def wait_for(records):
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
                if '[READ:' in line:
                    raise RuntimeError('workload began before load capture')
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

def capture(label, records, question):
    # A watcher restart preserves successful CPU captures, including a failed
    # companion hardware command. Never silently replace the original evidence.
    previous = P / (label + '-status.json')
    if previous.exists():
        assert json.loads(previous.read_text())['state'] == 'CAPTURED'
        return
    progress = wait_for(records)
    who, proc = identity()
    cgroup = (proc / 'cgroup').read_text().strip().split('::')[1].lstrip('/')
    assert (Path('/sys/fs/cgroup') / cgroup).is_dir()
    data = P / (label + '-perf.data')
    assert not data.exists()
    record = ['sudo', '-n', 'perf', 'record', '--no-buildid-mmap', '-a',
              '-e', 'cpu-clock', '-G', cgroup, '-F', '99', '--call-graph', 'fp',
              '-o', str(data), '--', 'sleep', '10']
    events = ('cycles,instructions,mem_load_retired.l1_hit,'
              'mem_load_retired.l3_miss,mem_load_l3_hit_retired.xsnp_fwd')
    stat = ['sudo', '-n', 'perf', 'stat', '-a', '-e', events,
            '-G', cgroup, '--', 'sleep', '10']
    save(label + '-decision.json', {
        'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'identity': who, 'progress': progress, 'question': question,
        'record': record, 'stat': stat,
        'coverage': 'Existing benchmark cgroup, all CPUs and newly created threads. '
                    'Decode CPU samples by native PID; hardware totals include controller/observer.',
        'actions': 'If pacing still consumes substantial CPU, distinguish local locks, '
                   'shared clock retries and idle resets. If partition counter accesses '
                   'remain concentrated, check real counter addresses and hardware '
                   'forwarded-cache-hit events before changing layout.',
        'limitations': 'Zero raw event counts are not proof of no cache contention if '
                      'the virtual PMU does not report the reference L1 event.'})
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

capture('early-load', 750000000,
        'Did independent replenishment remove the measured caller futex contention, '
        'without replacing it with dominant clock retries or another wait?')
capture('deep-load', 1728000000,
        'During the first observed near-zero-insert compaction interval, which resources and dependencies '
        'limit feeding work, and do the hot per-range counters show cache contention?')

# One read-only address capture, after the CPU profile. The debugger pause is
# recorded separately; it is not included in the preceding CPU/event capture.
who, proc = identity()
script = P / 'partition_addresses.gdb'
argv = ['sudo', '-n', 'gdb', '--batch', '--nx', str(BINARY),
        '-ex', 'set pagination off', '-ex', 'set confirm off',
        '-ex', 'set debuginfod enabled off',
        '-ex', "ptype /o 'axiom::(anonymous namespace)::PartitionOutput'",
        '-ex', 'attach ' + str(who['native_pid']), '-x', str(script)]
save('partition-address-decision.json', {'identity': who, 'argv': argv,
    'question': 'Do concurrently executing partition workers write different fields '
                'on the same physical cache line in the result array?',
    'actions': {'shared_lines': 'Correlate actual fields with CPU/event samples and '
                                'review ownership before a layout change.',
                'no_shared_lines': 'Reject this explanation for the observed hot stores.'}})
started = time.monotonic()
with (P / 'partition-addresses.log').open('w') as out:
    result = subprocess.run(argv, stdout=out, stderr=subprocess.STDOUT, timeout=30)
save('partition-address-status.json', {'returncode': result.returncode,
    'total_debugger_seconds': time.monotonic() - started,
    'note': 'Total includes symbol loading before attach. Capture is read-only and detaches.'})
