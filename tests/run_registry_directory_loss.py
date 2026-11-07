#!/usr/bin/env python3
"""Run one retained Directory registry crash-image case."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--program', choices=('create', 'drop'), required=True)
    parser.add_argument('--phase', choices=('temp-lost', 'temp-partial', 'rename-lost', 'rename-kept'), required=True)
    args = parser.parse_args()
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='registry-directory-', dir=args.parent))
    with (root / 'native.log').open('x') as log:
        result = subprocess.run([args.binary, str(root / 'case'), args.program, args.phase],
                                stdout=log, stderr=subprocess.STDOUT, timeout=35)
    print((root / 'native.log').read_text(errors='replace'))
    print('Directory registry recovery evidence:', root)
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
