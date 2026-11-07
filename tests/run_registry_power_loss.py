#!/usr/bin/env python3
"""Run a pool registry publication loss case with retained evidence."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--program', choices=('create', 'drop'), required=True)
    parser.add_argument('--mode', choices=('drop', 'subset', 'tear'), required=True)
    parser.add_argument('--boundary', type=int, choices=(1, 2, 3), required=True)
    parser.add_argument('--seed', type=int, default=1)
    args = parser.parse_args()
    if args.seed < 0:
        parser.error('seed must be nonnegative')
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='registry-loss-', dir=args.parent))
    argv = [args.binary, str(root / 'case'), args.program, args.mode,
            str(args.boundary), str(args.seed)]
    with (root / 'native.log').open('x') as log:
        result = subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT, timeout=35)
    print((root / 'native.log').read_text(errors='replace'))
    print('Registry loss evidence:', root)
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
