#!/usr/bin/env python3
"""Read-only verification of recorded tooling and the qualified repository source."""
import argparse
import hashlib
import json
from pathlib import Path


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_text())


def main():
    here = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=here.parents[3])
    args = parser.parse_args()
    records = read(here / 'manifest.json')
    for name, entry in records['files'].items():
        if sha(here / name) != entry['sha256']:
            raise SystemExit('Recorded input differs: ' + name)

    packet = here / 'packet'
    manifest = read(packet / 'candidate-manifest.json')
    documentation = {
        name: entry['current_sha256'] for name, entry in
        read(packet / 'final-verification.json')['post_run_documentation_changes'].items()
    }
    integration = here.parent.parent / '20261027-main-integration/verification.json'
    documentation.update(read(integration)['integration_documentation_sha256'])
    if any(not name.startswith('docs/') for name in documentation):
        raise SystemExit('Documentation exceptions must only contain documentation')
    for name, expected in manifest['files'].items():
        if sha(args.source_root / name) != documentation.get(name, expected):
            raise SystemExit('Qualified source differs: ' + name)
    for mode in ('release', 'sanitizer'):
        result = read(packet / ('qualification-' + mode + '.json'))
        if (result['state'] != 'PASS' or len(result['selected_tests']) != 107
                or any(step['returncode'] for step in result['steps'])
                or result['source_manifest_sha256'] != sha(packet / 'candidate-manifest.json')):
            raise SystemExit('Invalid qualification record: ' + mode)
    print(json.dumps({'state': 'PASS', 'recorded_files': len(records['files']),
                      'qualified_source_files': len(manifest['files']),
                      'release_tests': 107, 'sanitizer_tests': 107,
                      'documentation_exceptions': sorted(documentation),
                      'scope': 'Identity and recorded-result verification; no tests or benchmarks rerun.'}, indent=2))


if __name__ == '__main__':
    main()
