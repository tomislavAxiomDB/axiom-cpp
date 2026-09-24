#!/usr/bin/env python3
"""Read-only scan/compaction interval view. Does not open a database."""
import argparse
import json
import pathlib


def summarize(first, last):
    seconds = (int(last['unix_us']) - int(first['unix_us'])) / 1e6
    if seconds <= 0:
        raise ValueError('nonpositive sample interval')
    keys = ('scans', 'items', 'runs', 'pages', 'waves', 'errors',
            'scan_io_bytes', 'cmp_read_bytes', 'cmp_write_bytes')
    delta = {k: int(last[k]) - int(first[k]) for k in keys}
    if any(v < 0 for v in delta.values()):
        raise ValueError('counter epoch changed')
    scans = delta['scans']
    per_scan = lambda n: n / scans if scans else None
    return dict(start_unix_us=int(first['unix_us']), end_unix_us=int(last['unix_us']),
        seconds=seconds, scans=scans, scans_per_second=scans / seconds,
        runs_per_scan=per_scan(delta['runs']), pages_per_scan=per_scan(delta['pages']),
        returned_rows_per_scan=per_scan(delta['items']), waves_per_scan=per_scan(delta['waves']),
        physical_scan_pages_per_scan=per_scan(delta['scan_io_bytes'] / 4096),
        scan_read_MiB_s=delta['scan_io_bytes'] / seconds / 2**20,
        compaction_read_MiB_s=delta['cmp_read_bytes'] / seconds / 2**20,
        compaction_write_MiB_s=delta['cmp_write_bytes'] / seconds / 2**20,
        scan_errors=delta['errors'], tiers=last['tiers'])


def analyze(path, seconds=60, ending_us=None, starting_us=None):
    rows = []
    with path.open() as stream:
        header = stream.readline().rstrip('\n').split('\t')
        for line in stream:
            fields = line.rstrip('\n').split('\t')
            if line.endswith('\n') and len(fields) == len(header) and fields[0].isdigit():
                row = dict(zip(header, fields))
                if ending_us is None or int(row['unix_us']) <= ending_us:
                    rows.append(row)
    if seconds <= 0 or len(rows) < 2:
        raise ValueError('insufficient samples or invalid interval')
    end = int(rows[-1]['unix_us'])
    lower = starting_us if starting_us is not None else end - seconds * 1e6
    first = next((r for r in rows if int(r['unix_us']) >= lower), rows[-1])
    return summarize(first, rows[-1])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('--seconds', type=float, default=60)
    parser.add_argument('--ending-us', type=int)
    args = parser.parse_args()
    print(json.dumps(analyze(args.root / 'routing-samples.tsv.scans.tsv',
                             args.seconds, args.ending_us), allow_nan=False))
