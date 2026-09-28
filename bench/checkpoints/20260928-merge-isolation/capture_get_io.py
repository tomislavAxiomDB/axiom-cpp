#!/usr/bin/env python3
"""Read ONLY existing IoAccount counters; never attach/stop or write the engine.

Exact candidate PID/start identity and ELF symbol are checked before each read.
The compiled header's layout is seven64-byte Counters then five3096-byte
pressure histograms. Snapshot fields are independent relaxed atomics, not a
transaction. No call is injected into the process and no DB files are read.
"""
import datetime
import json
import os
import pathlib
import struct
import subprocess
import sys
import time

ROOT = pathlib.Path('/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0')
PID, TICKS = '1392268', '98493576'
SYMBOL = 'axiom::IoAccount::Instance()::inst'
CLASSES = ('get', 'compaction_read', 'compaction_write', 'flush_write', 'wal_write', 'wal_fsync', 'scan')
HISTOGRAMS = ('get_by_compaction_depth_at_issue', 'get_q0_by_write_depth_at_issue',
    'clock_pair_control', 'get_by_max_endpoint_compaction_depth', 'get_by_sampled_preemption')


def snapshot():
    proc = pathlib.Path('/proc', PID)
    assert proc.joinpath('stat').read_text().rsplit(') ', 1)[1].split()[19] == TICKS
    binary = ROOT/'ycsb'
    assert os.path.samefile(proc/'exe', binary)
    symbols = subprocess.check_output(['nm', '-S', '-C', binary], text=True)
    matches = [parts for line in symbols.splitlines()
        if len(parts := line.split(maxsplit=3)) == 4 and parts[3] == SYMBOL]
    assert len(matches) == 1
    value, size, _, name = matches[0]
    assert name == SYMBOL and int(size, 16) == 7*64 + 5*3096
    maps = [line.split(maxsplit=5) for line in proc.joinpath('maps').read_text().splitlines()]
    inode = str(binary.stat().st_ino)
    bases = [int(m[0].split('-')[0], 16) for m in maps if m[2] == '00000000' and m[4] == inode]
    assert len(bases) == 1
    address = bases[0] + int(value, 16)
    assert any('rw' in m[1] and int(m[0].split('-')[0], 16) <= address and
        address + int(size, 16) <= int(m[0].split('-')[1], 16) for m in maps)
    fd = os.open(proc/'mem', os.O_RDONLY)
    try:
        began = time.monotonic_ns()
        raw = os.pread(fd, int(size, 16), address)
        ended = time.monotonic_ns()
    finally:
        os.close(fd)
    assert len(raw) == int(size, 16)
    counters = {label: dict(zip(('ops', 'bytes', 'busy_ns', 'inflight'),
        struct.unpack_from('<QQQq', raw, i*64))) for i, label in enumerate(CLASSES)}
    histograms = {}
    for i, label in enumerate(HISTOGRAMS):
        offset = 7*64 + i*3096
        histograms[label] = dict(count=list(struct.unpack_from('<9Q', raw, offset)),
            busy_ns=list(struct.unpack_from('<9Q', raw, offset+72)))
    return dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        monotonic_ns=ended, capture_ns=ended-began, pid=PID, start_ticks=TICKS,
        counters=counters, histograms=histograms)


if __name__ == '__main__':
    result = snapshot()
    if len(sys.argv) == 2:
        with pathlib.Path(sys.argv[1]).open('x') as out:
            json.dump(result, out, indent=2)
        print(json.dumps(dict(path=sys.argv[1], utc=result['utc'], capture_ns=result['capture_ns'])))
    else:
        print(json.dumps(result))
