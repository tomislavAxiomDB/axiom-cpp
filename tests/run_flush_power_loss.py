#!/usr/bin/env python3
"""Run one pool SST-page loss case with retained evidence."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--mode', choices=('drop', 'subset', 'tear'), required=True)
    parser.add_argument('--operation', choices=('flush', 'compaction'), default='flush')
    parser.add_argument('--boundary', type=int, choices=(1, 2), default=1)
    args = parser.parse_args()
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='flush-loss-', dir=args.parent))
    with (root / 'native.log').open('x') as log:
        result = subprocess.run([args.binary, str(root / 'case'), args.mode, args.operation, str(args.boundary)],
                                stdout=log, stderr=subprocess.STDOUT, timeout=35)
    print((root / 'native.log').read_text(errors='replace'))
    print('Flush loss evidence:', root)
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
