#!/usr/bin/env python3
"""Retain each independent overlay-contract case under the test build."""
import argparse
from pathlib import Path
import subprocess
import tempfile

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True)
    parser.add_argument('--parent', type=Path, required=True)
    args = parser.parse_args()
    args.parent.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='overlay-contract-', dir=args.parent))
    with (root / 'native.log').open('x') as log:
        result = subprocess.run([args.binary, str(root / 'case')], stdout=log, stderr=subprocess.STDOUT)
    print((root / 'native.log').read_text(errors='replace'))
    print('Overlay contract artifacts:', root)
    return result.returncode

if __name__ == '__main__': raise SystemExit(main())
