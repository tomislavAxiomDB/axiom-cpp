#!/usr/bin/env python3
"""Bind successful root-owned reports and frozen binary; never select or launch."""
import datetime
import json
import sys
sys.dont_write_bytecode = True
from stage_guard import S, digest, verify_candidate_reports, verify_staging


def main():
    verify_staging()
    identities = verify_candidate_reports()
    binding = {
        'state': 'QUALIFIED_AND_BOUND',
        'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'sha256': identities,
        'staging_manifest_sha256': digest(S / 'manifest.json'),
        'scope': 'A only; successful qualification and build verified. Execution remains unselected.',
    }
    with (S / 'candidate-binding.json').open('x') as output:
        output.write(json.dumps(binding, indent=2) + '\n')
    print('PASS: candidate reports and frozen binary bound; execution selection unchanged.')


if __name__ == '__main__':
    main()
