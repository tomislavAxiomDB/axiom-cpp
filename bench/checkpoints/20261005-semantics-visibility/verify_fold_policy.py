#!/usr/bin/env python3
"""Check policy activation and completed legal folds; zero eligible folds is valid.

Changing memtable size can change the available geometry. Do not manufacture a
fold or reject a correct benchmark merely because no incoming/resident pair met
the configured 4:1 threshold. Report the measured outcome instead.

Corrected 2026-10-01 from bench/checkpoints/20260922-v39-pipeline-sweep (frozen
copy sha256 0da7c9bd...6362, which stays unchanged in historical packets). Only
the retry rule changed: an output allocation between identical claim retries is
legal when it belongs to a different merge that completed. The frozen rule
rejected every intervening allocation because alloc-out lines carry no owner;
that held only while required merges could not run during a pending fold claim.
"""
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
ALLOC = re.compile(r'\[tiering\] alloc-out bucket-(\d+)\b')
# compaction.cpp prints this once per merge, after its output is published and
# before its inputs are retired; the same merge printed alloc-out for that output.
COMPLETE = re.compile(r'\[tiering\] free-inputs[^\n]*? \(out=bucket-(\d+)\)')


def completions(events):
    """Pair each alloc-out with the same merge's free-inputs (same output id).

    An allocation is paired only with the next completion of that output id
    before the id is allocated again; a released (failed or abandoned) attempt
    therefore stays unpaired. Returns {allocation offset: completion offset}.
    """
    open_alloc, paired = {}, {}
    for offset, kind, match in events:
        if kind == 'allocation':
            open_alloc[int(match.group(1))] = offset
        elif kind == 'completion':
            start = open_alloc.pop(int(match.group(1)), None)
            if start is not None:
                paired[start] = offset
    return paired


def fold_events(text):
    """Group identical pre-allocation retries, never multiple started merges.

    database.cpp logs the claim before SettleReleasedMigrationForSource and
    on_output_allocated may defer untouched work. compaction.cpp prints alloc-out
    only AFTER that callback succeeds. Require identical retry payloads, exactly
    one allocation of the committed output, every attempt before that allocation,
    and every other allocation between attempts owned by a different merge that
    completed. Preserve every attempt and byte offset for audit.
    """
    events = sorted([(m.start(), 'claim', m) for m in CLAIM.finditer(text)] +
                    [(m.start(), 'commit', m) for m in COMMIT.finditer(text)] +
                    [(m.start(), 'allocation', m) for m in ALLOC.finditer(text)] +
                    [(m.start(), 'completion', m) for m in COMPLETE.finditer(text)])
    paired = completions(events)
    pending, completed = {}, []
    for offset, kind, match in events:
        if kind == 'completion':
            continue
        values = tuple(map(int, match.groups()))
        if kind == 'allocation':
            for group in pending.values():
                group['allocations'].append((offset, values[0]))
            continue
        key = (values[0], values[2])
        if kind == 'claim':
            if key in pending:
                group = pending[key]
                if group['claim'] != values:
                    raise ValueError('changed claim or retry after output allocation')
                group['attempt_offsets'].append(offset)
            else:
                pending[key] = dict(claim=values, attempt_offsets=[offset], allocations=[])
            continue
        if key not in pending:
            raise ValueError('unclaimed or duplicate fold commit')
        group = pending.pop(key)
        own = [pos for pos, output in group['allocations'] if output == values[1]]
        if len(own) != 1:
            raise ValueError('committed fold requires exactly one matching output allocation')
        if group['attempt_offsets'][-1] > own[0]:
            raise ValueError('changed claim or retry after output allocation')
        attributed = []
        for pos, output in group['allocations']:
            if pos == own[0] or pos > group['attempt_offsets'][-1]:
                continue
            if pos not in paired:
                raise ValueError('unattributed output allocation between fold claim retries')
            attributed.append(dict(allocation_offset=pos, output=output,
                                   completion_offset=paired[pos]))
        completed.append(dict(claim=group['claim'], attempt_offsets=group['attempt_offsets'],
                              allocation_offset=own[0], commit_offset=offset,
                              commit=values, other_merge_allocations=attributed))
    if pending:
        raise ValueError('uncommitted fold')
    return completed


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
    groups = fold_events(text)
    return dict(validation='PASS', enabled=True, minimum_payload_ratio=4,
                claimed=len(claims), committed=len(commits), claims=claims, commits=commits,
                preallocation_retries=len(claims)-len(commits), completed_folds=groups,
                no_eligible_fold_is_valid=True)


if __name__ == '__main__':
    print(json.dumps(analyze(pathlib.Path(sys.argv[1]).read_text()), indent=2))
