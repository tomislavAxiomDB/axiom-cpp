#!/usr/bin/env python3
"""Read only the pool catalog; caller must hold the benchmark lock and verify idle identity."""
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from inspect_storage_pool import load_catalog


def main():
    device, physical, capacity = sys.argv[1:]
    fd = os.open(device, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
    try:
        info, _, used = load_catalog(lambda at, size: os.pread(fd, size, at),
                                     int(physical), int(capacity))
    finally:
        os.close(fd)
    print(json.dumps({'free_bytes': (info['unit_count'] - len(used)) * info['unit_bytes'],
                      'allocated_bytes': len(used) * info['unit_bytes'],
                      'capacity_bytes': info['capacity_bytes'], 'open_mode': 'O_RDONLY'}))


if __name__ == '__main__':
    main()
