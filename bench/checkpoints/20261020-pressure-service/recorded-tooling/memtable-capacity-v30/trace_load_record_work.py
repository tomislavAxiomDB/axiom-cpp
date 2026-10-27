#!/usr/bin/env python3
"""Separate record size from record passes in existing unique-key load logs."""
import collections
import json
from pathlib import Path
import re

from merge_totals import summarize

P = Path(__file__).resolve().parent
R = P.parent


def trace(packet):
    log = packet / 'run.log'
    coverage = summarize(log)
    repairs = {r['line']: r['input_bytes']
               for r in coverage['repaired_split_records']}
    active = {}
    live = {}
    jobs = []
    unmatched = []
    for number, line in enumerate(log.open(), 1):
        if line.startswith('Load throughput'):
            break
        match = re.search(r'cooperative-plan out=bucket-(\d+) tasks=', line)
        if match:
            out = int(match[1])
            work = re.search(r'input-work-bytes=(\d+) reader-prefetch=', line[match.end():])
            size = int(work[1]) if work else repairs.get(number)
            if out in active:
                unmatched.append(dict(reason='reused output before parsed completion', job=active.pop(out)))
            if size is not None:
                active[out] = dict(out=out, level=1+(out-32)//8,
                                   plan_line=number, input_bytes=size)
        match = re.search(r'route-flip sweep: bucket-(\d+) keys=(\d+)', line)
        if match and int(match[1]) in active:
            active[int(match[1])]['records'] = int(match[2])
        match = re.search(r'\[tiering\] free-inputs(.*?) \(out=bucket-(\d+)\)', line)
        if match and int(match[2]) in active:
            out = int(match[2])
            job = active[out]
            inputs = [int(x) for x in re.findall(r'bucket-(\d+)', match[1])]
            job['inputs'] = [dict(out=i, prior_load_job=live.get(i)) for i in inputs]
            for i in inputs:
                live.pop(i, None)
        match = re.search(r'merge bucket-(\d+) phases:.*total=([\d.]+)', line)
        if match:
            out = int(match[1])
            job = active.pop(out, None)
            if job is None or 'records' not in job:
                unmatched.append(dict(reason='completion without complete plan and record count',
                                      line=number, out=out, job=job))
                continue
            job.update(completion_line=number, elapsed_seconds=float(match[2]),
                       input_bytes_per_record=job['input_bytes']/job['records'])
            # Refer only to an immutable completed job, never to a reusable bucket.
            job['index'] = len(jobs)
            jobs.append(job)
            live[out] = job['index']
    totals = collections.defaultdict(lambda:dict(jobs=0,input_bytes=0,records=0))
    for job in jobs:
        row = totals['L'+str(job['level'])]
        row['jobs'] += 1
        row['input_bytes'] += job['input_bytes']
        row['records'] += job['records']
    for row in totals.values():
        row['input_bytes_per_record'] = row['input_bytes']/row['records']
    return dict(packet=str(packet), levels=dict(totals), jobs=jobs,
                unmatched=unmatched, incomplete_at_load_end=list(active.values()),
                log_coverage=coverage)


def main():
    arms = dict(september='september-control', control='ycsb-partition-result-alignment-v29',
                capacity='ycsb-memtable-capacity-v30')
    result = dict(scope='Completed load merges only; unique inserted keys make output records equal input records. Input page bytes exclude routing side files. Missing log fields are reported, not inferred.',
                  arms={name:trace(R/path/'a5b') for name,path in arms.items()})
    (P/'load-record-work.json').write_text(json.dumps(result,indent=2)+'\n')
    for name, row in result['arms'].items():
        print(name, json.dumps(dict(levels=row['levels'], unmatched=len(row['unmatched']),
                                    incomplete=len(row['incomplete_at_load_end']))))
        print('deep jobs', json.dumps([j for j in row['jobs'] if j['level']>=4]))


if __name__ == '__main__':
    main()
