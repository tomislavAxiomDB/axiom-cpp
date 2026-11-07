#!/usr/bin/env python3
"""Run one bounded WAL loss case in a fresh retained artifact directory."""
import argparse
from pathlib import Path
import subprocess
import tempfile

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--backend', choices=('directory', 'pool'), required=True)
    parser.add_argument('--mode', choices=('drop', 'subset', 'tear'), required=True)
    parser.add_argument('--program', choices=('batch', 'transaction'), required=True)
    parser.add_argument('--boundary', type=int, required=True)
    parser.add_argument('--seed', type=int, required=True)
    args = parser.parse_args()
    if args.seed < 0 or args.boundary not in ((1, 2) if args.backend == 'pool' else (1,)):
        parser.error('invalid seed or sync boundary')
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='power-loss-', dir=args.parent))
    argv = [args.binary, str(root / 'case'), args.backend, args.mode, args.program,
            str(args.boundary), str(args.seed)]
    with (root / 'native.log').open('x') as log:
        result = subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT)
    print((root / 'native.log').read_text(errors='replace'))
    print('Loss model trace and artifacts:', root)
    return result.returncode

if __name__ == '__main__': raise SystemExit(main())
