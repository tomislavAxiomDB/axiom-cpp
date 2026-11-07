#!/usr/bin/env python3
"""Run a bounded concurrent reference-model fixture and retain its evidence."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--backend', choices=('directory', 'pool'), required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--rounds', type=int, required=True)
    parser.add_argument('--keys', type=int, required=True)
    parser.add_argument('--value-bytes', type=int, required=True)
    parser.add_argument('--timeout-seconds', type=int, required=True)
    args = parser.parse_args()
    if args.seed < 0 or args.rounds < 4 or args.keys < 4 or min(args.value_bytes, args.timeout_seconds) <= 0:
        parser.error('invalid fixture dimensions')
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='concurrent-model-', dir=args.parent))
    command = [args.binary, str(root / 'case'), str(args.seed), str(args.rounds),
               str(args.keys), str(args.value_bytes), args.backend]
    print('Concurrent model evidence:', root, flush=True)
    with (root / 'native.log').open('x') as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                timeout=args.timeout_seconds)
    print((root / 'native.log').read_text(errors='replace'))
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
