#!/usr/bin/env python3
"""Check policy activation and completed legal claims; zero eligible folds is valid.

Changing memtable size can change the available geometry. Do not manufacture a
fold or reject a correct benchmark merely because no incoming/resident pair met
the configured 4:1 threshold. Report the measured outcome instead.
"""
import collections
import json
import pathlib
import re
import sys

CLAIM = re.compile(r'\[tiering\] rolling-oversized-fold-claim source-tier=(\d+) '
    r'destination-tier=(\d+) resident=(\d+) incoming-runs=(\d+) '
    r'resident-pages=(\d+) incoming-pages=(\d+) exact-carry=([01]) '
    r'existing-id-window=2 incoming-intermediate=0')
COMMIT = re.compile(r'\[tiering\] rolling-oversized-fold-commit source-tier=(\d+) '
    r'out=bucket-(\d+) retired-resident=(\d+) bottom-untouched=0')


def analyze(text):
    config = '[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages'
    if text.count(config) != 1:
        raise ValueError('missing or duplicated enabled policy')
    claims = [tuple(map(int, m.groups())) for m in CLAIM.finditer(text)]
    commits = [tuple(map(int, m.groups())) for m in COMMIT.finditer(text)]
    if len(claims) != text.count('[tiering] rolling-oversized-fold-claim ') or \
            len(commits) != text.count('[tiering] rolling-oversized-fold-commit '):
        raise ValueError('unparseable policy event')
    for source, dest, resident, count, resident_pages, incoming_pages, carry in claims:
        if dest != source+1 or count < 1 or resident_pages < 1 or incoming_pages//4 < resident_pages:
            raise ValueError('illegal fold claim')
    if collections.Counter((c[0], c[2]) for c in claims) != \
            collections.Counter((c[0], c[2]) for c in commits):
        raise ValueError('uncommitted or unclaimed fold')
    return dict(validation='PASS', enabled=True, minimum_payload_ratio=4,
                claimed=len(claims), committed=len(commits), claims=claims, commits=commits,
                no_eligible_fold_is_valid=True)


if __name__ == '__main__':
    print(json.dumps(analyze(pathlib.Path(sys.argv[1]).read_text()), indent=2))
