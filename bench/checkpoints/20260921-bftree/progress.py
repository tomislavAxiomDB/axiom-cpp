#!/usr/bin/env python3
"""Read-only progress, resource and file geometry for an exact tracked run."""
import argparse
import csv
import json
import pathlib
import re


def progress(root):
    status = dict(line.split('=', 1) for line in (root / 'tracked-service.status').read_text().splitlines())
    result = dict(root=str(root), state=status['state'], unit=status['unit'])
    log = root / 'run.log'
    phases = {'load': [], 'run': []}
    phase = None
    if log.exists():
        for line in log.read_text().splitlines():
            if line.startswith('Load threads:'):
                phase = 'load'
            elif line.startswith('Run threads:'):
                phase = 'run'
            beat = re.search(r'([0-9]+) sec: ([0-9]+) operations;', line)
            if beat and phase:
                seconds, operations = map(int, beat.groups())
                if phase == 'run' and status.get('workload_letter') == 'F':
                    read = re.search(r'\[READ: Count=([0-9]+)\b', line)
                    if read:
                        operations = int(read[1])  # Every F transaction performs one read.
                phases[phase].append((seconds, operations))
            if re.search(r'_(?:FAILED): Count=[1-9]|panicked at|BFTREE_UNCLEAN_CLOSE', line):
                result.setdefault('errors', []).append(line)
        beats = phases[phase] if phase else []
        if beats:
            seconds, operations = beats[-1]
            result.update(phase=phase, seconds=seconds, operations=operations,
                          mean_ops_s=operations / seconds if seconds else 0)
            if len(beats) > 1 and beats[-2][0] < seconds:
                result['recent_ops_s'] = (operations - beats[-2][1]) / (seconds - beats[-2][0])
            earlier = [beat for beat in beats if beat[0] <= seconds - 60]
            if earlier:
                result['last_60s_ops_s'] = (operations - earlier[-1][1]) / (seconds - earlier[-1][0])
        if any(marker in log.read_text() for marker in ('BFTREE_SNAPSHOT_BEGIN', 'BFTREE_CLOSE_BEGIN')) \
                and status['state'] == 'RUNNING':
            result['phase'] = 'cleanup'
    pid = status.get('ycsb_pid')
    proc = pathlib.Path('/proc', pid or '0')
    if proc.exists() and (proc / 'stat').read_text().rsplit(') ', 1)[1].split()[19] == status.get('ycsb_start_ticks'):
        result['pid'] = int(pid)
        metrics = dict(re.findall(r'^(VmRSS|VmHWM|Threads):\s+([0-9]+)', (proc / 'status').read_text(), re.M))
        result.update({key + ('_kib' if key != 'Threads' else ''): int(value) for key, value in metrics.items()})
    sample = root / 'run-cpu-io.tsv'
    if sample.exists():
        with sample.open() as stream:
            stream.readline()
            rows = list(csv.DictReader(stream, delimiter='\t'))
        if len(rows) > 1:
            last = rows[-1]
            first = next((r for r in reversed(rows) if float(r['uptime_seconds']) <=
                          float(last['uptime_seconds']) - 30), rows[0])
            elapsed = float(last['uptime_seconds']) - float(first['uptime_seconds'])
            if elapsed > 0:
                result['recent_cpu_cores'] = sum(int(last[key]) - int(first[key]) for key in
                                                ('proc_user_ticks', 'proc_system_ticks')) / 100 / elapsed
                result['device_read_mib_s'] = (int(last['dev_read_sectors']) - int(first['dev_read_sectors'])) / 2048 / elapsed
                result['device_write_mib_s'] = (int(last['dev_write_sectors']) - int(first['dev_write_sectors'])) / 2048 / elapsed
    database = pathlib.Path(status['database'])
    result['storage'] = {p.name: dict(bytes=p.stat().st_size, allocated_bytes=p.stat().st_blocks * 512)
                         for p in database.parent.iterdir() if p.is_file()}
    memory = root / 'memory-samples.jsonl'
    if memory.exists():
        complete = memory.read_text().rsplit('\n', 1)[0].splitlines()
        if complete:
            last = json.loads(complete[-1])
            result['memory'] = {key: last[key] for key in ('phase', 'native_rss_bytes',
                'cgroup_current_bytes', 'cgroup_peak_bytes', 'wal_cached_bytes',
                'cgroup_dirty_bytes', 'cgroup_writeback_bytes')}
            result['memory']['data_cached_bytes'] = last['files'].get('data', {}).get('res', 0)
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    args = parser.parse_args()
    print(json.dumps(progress(args.root), indent=2))
