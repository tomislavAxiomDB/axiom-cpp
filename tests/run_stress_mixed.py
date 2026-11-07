#!/usr/bin/env python3
"""Run a timed mixed correctness fixture, retaining its database and results."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--backend', choices=('directory', 'pool'), required=True)
    for name in ('seed', 'seconds', 'threads', 'keys', 'value-bytes', 'timeout-seconds'):
        parser.add_argument('--' + name, type=int, required=True)
    args = parser.parse_args()
    if (args.seed < 0 or args.seconds <= 0 or args.threads < 2 or args.keys < 4 or
            args.value_bytes <= 0 or args.timeout_seconds <= args.seconds):
        parser.error('invalid fixture dimensions or timeout')
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='stress-mixed-', dir=args.parent))
    command = [args.binary, str(root / 'case'), str(args.seed), str(args.seconds),
               str(args.threads), str(args.keys), str(args.value_bytes), args.backend]
    (root / 'command.json').write_text(json.dumps(command, indent=2) + '\n')
    print('Mixed correctness evidence:', root, flush=True)
    with (root / 'native.log').open('x') as log:
        process = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                 timeout=args.timeout_seconds)
    if process.returncode:
        print((root / 'native.log').read_text(errors='replace'))
        return process.returncode
    result = json.loads((root / 'case/result.json').read_text())
    if result['state'] != 'PASS' or result['maintenance_cycles'] < 1:
        raise RuntimeError('mixed fixture did not complete concurrent flush/compaction')
    print('PASS:', sum(w['completed'] for w in result['workers']), 'operations,',
          result['maintenance_cycles'], 'concurrent maintenance cycles', flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
