#!/usr/bin/env python3
"""Join oversized-fold decisions to an archived completed merge-work ledger.

Read-only: no database access, workload launch, or live process inspection.
The ledger identifies recycled bucket IDs by allocation offset. Page counts
are admission payload counts, not measured total device bytes or CPU work.
"""
import argparse
import collections
import json
import pathlib
import re

CLAIM = re.compile(
    r'\[tiering\] rolling-oversized-fold-claim source-tier=(\d+) '
    r'destination-tier=(\d+) resident=(\d+) incoming-runs=(\d+) '
    r'resident-pages=(\d+) incoming-pages=(\d+) exact-carry=([01]) '
    r'existing-id-window=2 incoming-intermediate=0')
COMMIT = re.compile(
    r'\[tiering\] rolling-oversized-fold-commit source-tier=(\d+) '
    r'out=bucket-(\d+) retired-resident=(\d+) bottom-untouched=0')


def require(condition, message):
    if not condition:
        raise ValueError(message)


def join_fold(claim, job):
    require(claim['destination_tier'] == claim['source_tier'] + 1,
            'fold changed the ordinary output tier')
    require(claim['resident_pages'] > 0 and
            claim['incoming_pages'] // 4 >= claim['resident_pages'],
            'fold does not meet the payload threshold')
    inputs = job['inputs']
    require(len(inputs) == len(job['input_ids']) == claim['incoming_runs'] + 1,
            'missing or extra input lineage')
    resident = [row for row in inputs if row['id'] == claim['resident']]
    require(len(resident) == 1, 'resident is not consumed exactly once')
    resident = resident[0]
    incoming_records = sum(row['records'] for row in inputs
                           if row['id'] != claim['resident'])
    result = dict(claim, output_id=job['id'],
        allocation_offset=job['allocation_offset'],
        allocated_phase=job['allocated_phase'],
        completed_phase=job['completed_phase'],
        resident_records=resident['records'], incoming_records=incoming_records,
        output_records=job['output_records'],
        incoming_to_resident_pages=claim['incoming_pages'] / claim['resident_pages'],
        resident_payload_fraction_of_incoming=claim['resident_pages'] / claim['incoming_pages'],
        input_lineage=inputs)
    if 'retire_end_us' in job and 'begin_us' in job:
        result['merge_elapsed_seconds'] = (job['retire_end_us'] - job['begin_us']) / 1e6
    if 'producer_end_us' in job and 'begin_us' in job:
        result['producer_elapsed_seconds'] = (job['producer_end_us'] - job['begin_us']) / 1e6
    if 'profile' in job:
        result['route_profile'] = job['profile']
    return result


def analyze(root, ledger):
    require(pathlib.Path(ledger['root']).resolve() == root.resolve(), 'wrong ledger root')
    require(not ledger['missing_lineage'], 'incomplete merge lineage')
    text = (root / 'run.log').read_text()
    claims = list(CLAIM.finditer(text))
    commits = list(COMMIT.finditer(text))
    require(len(claims) == text.count('[tiering] rolling-oversized-fold-claim '),
            'incomplete/interleaved claim line')
    require(len(commits) == text.count('[tiering] rolling-oversized-fold-commit '),
            'incomplete/interleaved commit line')
    pending = collections.defaultdict(collections.deque)
    events = sorted([(m.start(), 'claim', m) for m in claims] +
                    [(m.start(), 'commit', m) for m in commits])
    completed = []
    for offset, kind, match in events:
        if kind == 'claim':
            keys = ('source_tier', 'destination_tier', 'resident', 'incoming_runs',
                    'resident_pages', 'incoming_pages', 'exact_carry')
            claim = dict(zip(keys, map(int, match.groups())), claim_offset=offset)
            pending[(claim['source_tier'], claim['resident'])].append(claim)
            continue
        source, output, resident = map(int, match.groups())
        require(bool(pending[(source, resident)]), 'commit has no preceding claim')
        claim = pending[(source, resident)].popleft()
        jobs = [job for job in ledger['jobs'] if job['id'] == output and
                claim['claim_offset'] < job['allocation_offset'] < offset]
        require(len(jobs) == 1, 'ambiguous output incarnation')
        completed.append(join_fold(dict(claim, commit_offset=offset), jobs[0]))
    uncommitted = [row for queue in pending.values() for row in queue]
    require(not uncommitted, 'uncommitted oversized fold')
    return dict(root=str(root), claimed=len(claims), committed=len(completed),
        folds=completed, caveats=[
            'Admission compares readable data pages; record ratios can differ with variable values.',
            'Resident payload cost <=25% of incoming payload per admitted fold, not a global write-amplification bound.',
            'Elapsed merge time overlaps other work; it is not added to phase runtime.',
            'Route profiles count repeated in-memory work, not on-disk rewrites.',
            'Output and absorbed input coexist during publication; this is not a surviving sibling pair.'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('ledger', type=pathlib.Path)
    parser.add_argument('--output', type=pathlib.Path)
    args = parser.parse_args()
    ledger = json.loads(args.ledger.read_text())
    if isinstance(ledger, list):
        require(len(ledger) == 1, 'supply a single-run ledger')
        ledger = ledger[0]
    result = json.dumps(analyze(args.root, ledger), indent=2, allow_nan=False) + '\n'
    if args.output:
        with args.output.open('x') as stream:
            stream.write(result)
    else:
        print(result, end='')


if __name__ == '__main__':
    main()
