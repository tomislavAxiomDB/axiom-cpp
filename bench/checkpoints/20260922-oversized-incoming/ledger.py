#!/usr/bin/env python3
"""Read-only completed-run accounting; no database access or workload launch.

Job identity is allocation log offset plus output ID, never the recycled ID
alone. Tier labels describe output placement at allocation, before any later
cohort rotation. Phase attribution is completion-based; spanning jobs are listed.
Adapted from 20260922-cohort-work-ledger: if an allocation print is interleaved,
a complete new cooperative plan AFTER the prior incarnation retired supplies
a disclosed allocation-offset proxy. Raw benchmark logs are never rewritten.
"""
import argparse
import bisect
import collections
import importlib.util
import json
import pathlib
import re

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location('route_work',
    HERE / 'route_work.py')
ROUTE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ROUTE)
INT_FIELDS = ROUTE.KEYS
TIME_FIELDS = ('fill', 'fill-read', 'fill-transpose', 'inner-partition',
    'bound', 'scatter', 'scatter-wait', 'group', 'insert', 'insert-lock-wait',
    'insert-lock-hold', 'remove', 'remove-lock-wait', 'remove-lock-hold', 'drain')


def profile(block):
    cleaned = ROUTE.INTERLEAVED.sub('', block)
    end = re.search(r' remove-stream-chunks=\d+(?:\s|$)', cleaned)
    if end is None:
        return None, ['unterminated']
    cleaned = cleaned[:end.end()]
    result, errors = {}, []
    for key in INT_FIELDS + TIME_FIELDS:
        pattern = r'(?<![\w-])' + re.escape(key) + r'=([\d.eE+-]+)(s?)(?=\s|$)'
        matches = re.findall(pattern, cleaned)
        if len(matches) != 1:
            errors.append(key)
        else:
            result[key] = float(matches[0][0]) if key in TIME_FIELDS else int(matches[0][0])
    if errors:
        return None, errors
    # These two arms use ordinary/fused-source merges, NOT stable resident
    # folds. Reject other paths rather than inventing population identities.
    if any(result[key] for key in ('reused-routes', 'refreshed-routes',
            'fused-routes', 'deferred-routes', 'omitted-routes')):
        return None, ['unsupported_resident_route_reuse']
    if result['output-routes'] != result['inserted-routes'] or \
            result['source-routes'] != result['removed-routes'] or \
            result['source-routes'] < result['output-routes']:
        return None, ['population_mismatch']
    return result, []


def analyze(root):
    log = (root / 'run.log').read_text()
    run_start = log.find('\nRun threads:')
    if run_start < 0:
        cleanup_start = log.index('\nLoad runtime(sec):')
        run_start = cleanup_start
    else:
        cleanup_start = log.index('\nRun runtime(sec):')
    phase = lambda pos: 'load' if pos < run_start else 'run' if pos < cleanup_start else 'cleanup'
    jobs, by_id, ranges, rejected = [], collections.defaultdict(list), [], []
    l0_ids = general = None
    cohorts = pending = False
    flush_records = collections.Counter()
    completed_merges = []
    offset = 0
    for line in log.splitlines(keepends=True):
        if line.startswith('AXIOM_CONFIG '):
            fields = dict(re.findall(r'(\w+)=(\S+)', line))
            general = int(fields['lsm_k_general'])
            l0_ids = int(fields['lsm_k_l0']) * int(fields['l0_max_generations'])
            ranges = [0, l0_ids, l0_ids + general]
        if '[config] rolling_cohorts=1 ' in line:
            cohorts = True
        if '[tiering] rolling-bottom-deepen ' in line:
            ranges.append(max(ranges) + general)
            pending = cohorts
        if '[tiering] cohort-rotate tiers=' in line:
            assert cohorts and pending
            ranges[-2], ranges[-1] = ranges[-1], ranges[-2]
            pending = False
        def allocate(value, evidence='allocation-line'):
            if by_id[value] and 'retire_end_us' not in by_id[value][-1]:
                raise ValueError(f'overlapping output incarnation: {value} at {offset}')
            tier = next(t for t, base in enumerate(ranges) if t and base <= value < base + general)
            item = dict(id=value, allocation_offset=offset, allocated_phase=phase(offset),
                destination_tier=tier, depth=len(ranges), rollover_destination=bool(pending and tier == len(ranges)-1),
                allocation_evidence=evidence, allocation_offset_is_proxy=evidence != 'allocation-line')
            jobs.append(item)
            by_id[value].append(item)

        alloc = re.search(r'\[tiering\] alloc-out bucket-(\d+)\b', line)
        if alloc:
            allocate(int(alloc[1]))

        def current(value):
            if not by_id[value]:
                raise ValueError(f'missing output allocation: {value} at {offset}')
            return by_id[value][-1]

        plan = re.search(r'\[tiering\] cooperative-plan out=bucket-(\d+) .*?input-work-bytes=(\d+)', line)
        if plan:
            value = int(plan[1])
            if not by_id[value] or 'retire_end_us' in by_id[value][-1]:
                allocate(value, 'cooperative-plan-after-prior-retirement')
            job = current(value)
            assert 'planned_input_bytes' not in job
            job['planned_input_bytes'] = int(plan[2])
        event = re.search(r'begin_unix_us=(\d+) end_unix_us=(\d+).*?phase=(merge\.producers\.(?:begin|complete)|route\.drain\.complete|merge-retire-delete) subject=bucket-(\d+)\b', line)
        if event:
            job = current(int(event[4]))
            field = {'merge.producers.begin': 'begin_us', 'merge.producers.complete': 'producer_end_us',
                'route.drain.complete': 'drain_end_us', 'merge-retire-delete': 'retire_end_us'}[event[3]]
            job[field] = int(event[2])
        transfer = re.search(r'\[tiering\] route-flip sweep: bucket-(\d+) keys=(\d+)\b', line)
        if transfer:
            job = current(int(transfer[1]))
            assert 'output_records' not in job
            job.update(output_records=int(transfer[2]), completed_phase=phase(offset),
                population_source='route-flip', population_offset=offset)
            completed_merges.append(job)
        retire = re.search(r'\[tiering\] free-inputs((?: bucket-\d+)+) \(out=bucket-(\d+)\)', line)
        if retire:
            current(int(retire[2]))['input_ids'] = list(map(int, re.findall(r'bucket-(\d+)', retire[1])))
        carry = re.search(r'\[tiering\] exact-carry-commit source-tier=(\d+) out=bucket-(\d+) bypassed-intermediate-records-upper-bound=(\d+) bypassed-input-sst-bytes=(\d+)', line)
        if carry:
            current(int(carry[2])).update(carry_source_tier=int(carry[1]),
                bypassed_records_bound=int(carry[3]), bypassed_sst_bytes=int(carry[4]))
        flush = re.search(r'\[axiom-flush-ranges\] subject=bucket-\d+ .*? records=(\d+) ', line)
        if flush:
            flush_records[phase(offset)] += int(flush[1])
        offset += len(line)
    profile_markers = list(re.finditer(re.escape(ROUTE.MARKER) + r'bucket-(\d+)\b', log))
    for index, marker in enumerate(profile_markers):
        next_pos = profile_markers[index+1].start() if index+1 < len(profile_markers) else len(log)
        candidates = by_id[int(marker[1])]
        ordinal = bisect.bisect_right([j['allocation_offset'] for j in candidates], marker.start()) - 1
        assert ordinal >= 0
        job = candidates[ordinal]
        data, errors = profile(log[marker.end():next_pos])
        if errors:
            rejected.append(dict(id=job['id'], allocation_offset=job['allocation_offset'], errors=errors))
        else:
            assert 'profile' not in job
            job['profile'] = data
            if 'output_records' in job:
                assert data['output-routes'] == job['output_records']
            else:
                # A split/interleaved route-flip line is not zero work. A
                # complete population-consistent profile plus final source
                # retirement independently identifies the completed output.
                assert 'retire_end_us' in job
                job.update(output_records=data['output-routes'],
                    completed_phase=phase(marker.start()),
                    population_source='profile-and-retirement',
                    population_offset=marker.start())
    completed_merges = [job for job in jobs if 'output_records' in job]

    # Recover the merge DAG. Sources were complete before output allocation;
    # names can be reused only after retirement, so the latest previous birth
    # of an input ID identifies its immutable generation, not a later reuse.
    births = collections.defaultdict(list)
    for flush in re.finditer(r'\[axiom-flush-ranges\] subject=bucket-(\d+) [^\n]*? records=(\d+) ', log):
        births[int(flush[1])].append(dict(position=flush.start(), records=int(flush[2]), kind='flush'))
    for ordinal, job in enumerate(jobs):
        if 'output_records' in job:
            births[job['id']].append(dict(position=job['population_offset'],
                records=job['output_records'], kind='merge', job=ordinal))
    for generations in births.values():
        generations.sort(key=lambda generation: generation['position'])
    missing_lineage = []
    for ordinal, job in enumerate(jobs):
        lineage = []
        for value in job.get('input_ids', []):
            generations = births[value]
            index = bisect.bisect_right([g['position'] for g in generations], job['allocation_offset']) - 1
            if index < 0:
                missing_lineage.append(dict(job=ordinal, input=value))
                continue
            generation = generations[index]
            lineage.append(dict(id=value, **generation))
            if generation['kind'] == 'merge':
                parent = jobs[generation['job']]
                assert 'consumer_job' not in parent, 'immutable output consumed twice'
                parent['consumer_job'] = ordinal
        job['inputs'] = lineage
        if lineage and len(lineage) == len(job.get('input_ids', [])) and 'profile' in job:
            assert sum(g['records'] for g in lineage) == job['profile']['source-routes']
    totals = collections.defaultdict(collections.Counter)
    for job in completed_merges:
        key = job['completed_phase'] + ':' + str(job['destination_tier'])
        total = totals[key]
        total['jobs'] += 1
        total['output_records'] += job['output_records']
        for field in ('planned_input_bytes', 'bypassed_records_bound', 'bypassed_sst_bytes'):
            if field in job:
                total[field] += job[field]
                total[field + '_jobs'] += 1
        if 'profile' in job:
            total['profiles'] += 1
            total.update(job['profile'])
        if all(field in job for field in ('begin_us', 'retire_end_us', 'producer_end_us')):
            total['job_elapsed_seconds_sum'] += (job['retire_end_us'] - job['begin_us']) / 1e6
            total['producer_elapsed_seconds_sum'] += (job['producer_end_us'] - job['begin_us']) / 1e6
            total['after_producer_seconds_sum'] += (job['retire_end_us'] - job['producer_end_us']) / 1e6
    return dict(root=str(root), cohort_mode=cohorts, flush_records=dict(flush_records),
        allocated_jobs=len(jobs), completed_jobs=len(completed_merges), profiles_emitted=len(profile_markers),
        rejected_profiles=rejected, missing_lineage=missing_lineage,
        allocation_proxies=[dict(id=j['id'], allocation_offset=j['allocation_offset'], evidence=j['allocation_evidence'])
                            for j in jobs if j['allocation_offset_is_proxy']],
        population_fallbacks=sum(j.get('population_source') == 'profile-and-retirement' for j in jobs),
        groups={k:dict(v) for k,v in sorted(totals.items())},
        crossing_jobs=[j for j in jobs if j.get('completed_phase') != j['allocated_phase']], jobs=jobs,
        caveats=['Completion-based phase assignment; crossing jobs are explicit.',
            'Tier labels are logical destination at allocation, before later rotations.',
            'Planned SST input bytes are not measured phase device I/O.',
            'Route time counters are summed worker elapsed time, NOT on-CPU or a critical-path sum.',
            'Copied/allocated bytes measure repeated work, not resident memory.',
            'Rejected/missing profiles or plans are reported, never counted as zero work.',
            'Allocation proxies use a complete plan after prior output retirement; they are explicit, not exact allocation timing.'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('roots', nargs='+', type=pathlib.Path)
    args = parser.parse_args()
    print(json.dumps([analyze(root) for root in args.roots], indent=2))
