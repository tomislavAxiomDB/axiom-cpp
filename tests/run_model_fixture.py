#!/usr/bin/env python3
"""Give each registered model case a fresh artifact root and retain its trace."""
import argparse
from pathlib import Path
import subprocess
import tempfile

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--backend', choices=('directory', 'pool'), required=True)
    parser.add_argument('--durability', choices=('wal', 'nowal'), required=True)
    parser.add_argument('--crash-after-acks', type=int)
    parser.add_argument('--timeout-ms', type=int)
    for name in ('seed', 'operations', 'keys', 'snapshots', 'value-bytes'):
        parser.add_argument('--' + name, type=int, required=True)
    args = parser.parse_args()
    if args.seed < 0 or min(args.operations, args.keys, args.snapshots, args.value_bytes) <= 0 or args.keys < 4:
        parser.error('invalid workload dimensions')
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='model-', dir=args.parent))
    argv = [args.binary, str(root / 'case'), str(args.seed), str(args.operations), str(args.keys),
            str(args.snapshots), str(args.value_bytes), 'v1', args.backend, args.durability]
    if args.crash_after_acks is not None:
        if args.durability != 'wal' or args.crash_after_acks <= 0 or args.timeout_ms is None or args.timeout_ms <= 0:
            parser.error('crash mode requires WAL, a positive acknowledgement count and --timeout-ms')
        argv = [args.binary, str(root / 'case'), str(args.seed), str(args.operations), str(args.keys),
                str(args.value_bytes), args.backend, str(args.crash_after_acks), str(args.timeout_ms)]
    with (root / 'native.log').open('x') as log:
        result = subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT)
    print((root / 'native.log').read_text(errors='replace'))
    print('Model trace and artifacts:', root)
    return result.returncode

if __name__ == '__main__': raise SystemExit(main())
