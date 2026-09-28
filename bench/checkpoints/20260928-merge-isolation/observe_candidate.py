#!/usr/bin/env python3
"""Bounded, read-only live progress and sampled resource deltas; no stop actions."""
import csv
import io
import json
import pathlib
import shutil
import sys

CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0')
ROOT = CAMPAIGN/'growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0'
sys.path.insert(0, str(CAMPAIGN))
from offered_progress import progress


def recent_rows(path, comment=False):
    if not path.exists():
        return []
    with path.open('rb') as f:
        if comment:
            f.readline()
        header = f.readline().decode().strip().split('\t')
        begin = f.tell()
        end = f.seek(0, 2)
        offset = max(begin, end - 256 * 1024)
        f.seek(offset)
        if offset > begin:
            f.readline()
        data = f.read()
    # Ignore a producer's incomplete last row, never infer missing counters.
    data = data[:data.rfind(b'\n') + 1]
    rows = list(csv.DictReader(io.StringIO(data.decode()), fieldnames=header, delimiter='\t'))
    return [r for r in rows if r.get(header[-1]) is not None]


def window(rows):
    if len(rows) < 2:
        return None
    last = rows[-1]
    old = [r for r in rows[:-1] if int(last['unix_us']) - int(r['unix_us']) >= 60000000]
    first = old[-1] if old else rows[0]
    return first, last, (int(last['unix_us']) - int(first['unix_us'])) / 1e6


def recent_get_latencies():
    path = ROOT/'phases.jsonl'
    if not path.exists():
        return None
    with path.open('rb') as f:
        end = f.seek(0, 2)
        f.seek(max(0, end - 8*1024*1024))
        lines = f.read().splitlines()
    samples = []
    for line in lines:
        try:
            e = json.loads(line)
        except (ValueError, UnicodeDecodeError):
            continue
        if e['event'] in ('offered_sample', 'offered_final'):
            samples.append(e)
    if not samples:
        return None
    last = samples[-1]
    old = [e for e in samples if last['elapsed_ns']-e['elapsed_ns'] >= 60000000000]
    if not old:
        return None
    first = old[-1]
    total = lambda e, kind, field: sum(s['ops']['READ'][kind][field] for s in e['slots'])
    result = dict(start_s=first['elapsed_ns']/1e9, end_s=last['elapsed_ns']/1e9)
    for kind in ('execution', 'queue_wait', 'response'):
        count = total(last, kind, 'count') - total(first, kind, 'count')
        result[kind+'_mean_us'] = ((total(last, kind, 'latency_ns') -
            total(first, kind, 'latency_ns')) / count / 1000) if count else None
    return result


def observe():
    p = progress(ROOT)
    status = p.pop('status', {})
    p.pop('root', None)
    if status.get('ycsb_pid'):
        proc = pathlib.Path('/proc', status['ycsb_pid'])
        if proc.exists():
            assert proc.joinpath('stat').read_text().rsplit(') ', 1)[1].split()[19] == status['ycsb_start_ticks']
            fields = dict(line.split(':', 1) for line in proc.joinpath('status').read_text().splitlines() if ':' in line)
            p.update(pid=status['ycsb_pid'], rss_gib=int(fields['VmRSS'].split()[0]) / 1048576,
                hwm_gib=int(fields['VmHWM'].split()[0]) / 1048576)
    w = window(recent_rows(ROOT/'cpu-io-samples.tsv', comment=True))
    if w and w[2] > 0:
        a, b, seconds = w
        delta = lambda k: int(b[k]) - int(a[k])
        p['device_process_recent'] = dict(seconds=seconds,
            read_mib_s=delta('dev_read_sectors') / 2048 / seconds,
            write_mib_s=delta('dev_write_sectors') / 2048 / seconds,
            process_cpu_cores=(delta('proc_user_ticks') + delta('proc_system_ticks')) / 100 / seconds)
    w = window(recent_rows(ROOT/'routing-samples.tsv.scans.tsv'))
    if w and w[2] > 0:
        a, b, seconds = w
        scans = int(b['scans']) - int(a['scans'])
        if scans > 0:
            p['scan_recent'] = dict(seconds=seconds, scans=scans,
                runs_per_scan=(int(b['runs']) - int(a['runs'])) / scans,
                pages_per_scan=(int(b['pages']) - int(a['pages'])) / scans)
    p['root_free_mib'] = shutil.disk_usage('/home/ubuntu').free / 2**20
    if p.get('kind') == 'OFFERED_WORKLOAD':
        p['get_recent'] = recent_get_latencies()
    return p


if __name__ == '__main__':
    print(json.dumps(observe()))
