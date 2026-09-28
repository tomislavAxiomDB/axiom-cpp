#!/usr/bin/env python3
"""Read-only process/device intervals aligned to an existing workload epoch."""
import argparse
import csv
import json
import pathlib


def windows(root, bounds):
    with (root / 'phases.jsonl').open() as stream:
        epoch = next(json.loads(line)['unix_us'] for line in stream if '"event":"run_epoch"' in line)
    with (root / 'cpu-io-samples.tsv').open() as stream:
        header = stream.readline()
        metadata = dict(part.split('=', 1) for part in header.split() if '=' in part)
        hz, sector = int(metadata['clk_tck']), int(metadata['sector_bytes'])
        rows = list(csv.DictReader(stream, delimiter='\t'))
    last_s = (int(rows[-1]['unix_us']) - epoch) / 1e6
    result = []
    for lo, hi in zip(bounds, bounds[1:]):
        samples = [r for r in rows if lo <= (int(r['unix_us']) - epoch) / 1e6 <= hi]
        if len(samples) < 2: continue
        first, last = samples[0], samples[-1]
        dt = (int(last['unix_us']) - int(first['unix_us'])) / 1e6
        delta = lambda key: int(last[key]) - int(first[key])
        cpu_s = (delta('proc_user_ticks') + delta('proc_system_ticks')) / hz
        result.append(dict(requested_begin_s=lo, requested_end_s=hi, horizon_reached=last_s >= hi,
            actual_begin_s=(int(first['unix_us']) - epoch) / 1e6,
            actual_end_s=(int(last['unix_us']) - epoch) / 1e6,
            sampled_seconds=dt, process_cpu_seconds=cpu_s, process_cpu_equivalent_cores=cpu_s / dt,
            read_bytes=delta('dev_read_sectors') * sector, write_bytes=delta('dev_write_sectors') * sector,
            read_ops=delta('dev_reads'), write_ops=delta('dev_writes'),
            device_io_busy_ms=delta('dev_io_ms'), device_weighted_io_ms=delta('dev_weighted_io_ms')))
    return dict(root=str(root), epoch_unix_us=epoch, last_sample_s=last_s, windows=result,
        caveat='device totals include foreground and background; CPU includes all process threads; boundary gaps retained')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('root', type=pathlib.Path)
    p.add_argument('--bounds', default='0,30,60,120,180')
    args = p.parse_args()
    bounds = list(map(float, args.bounds.split(',')))
    assert len(bounds) > 1 and bounds == sorted(set(bounds)) and bounds[0] >= 0
    print(json.dumps(windows(args.root, bounds), indent=2))
