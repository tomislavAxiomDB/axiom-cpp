#!/usr/bin/python3
"""Summarize observed producer threads without grouping idle writers by comm."""
import argparse
import collections
import json
from pathlib import Path


def category(frames):
    text = '\n'.join(frames)
    journal = 'StreamingRouteJournal' in text
    scatter = 'ScatterStreamingProducerBlock' in text
    condition = 'pthread_cond_wait' in text or 'condition_variable::wait' in text
    mutex = 'lll_lock_wait' in text or 'pthread_mutex_lock' in text
    if journal and condition:
        return 'journal_pending_write_condition_wait'
    if journal and ('pwrite+' in text or 'storage::pwrite(' in text):
        return 'journal_owner_direct_write'
    if scatter and mutex:
        return 'scatter_mutex_wait_requires_callsite_check'
    if 'CompactionReadPipeline::Wait' in text:
        return 'prefetch_completion_wait'
    if 'SortedRunReader' in text and ('pread+' in text or 'storage::pread(' in text):
        return 'source_direct_read'
    if condition:
        return 'other_condition_wait_requires_callsite_check'
    if mutex:
        return 'other_mutex_wait'
    if any(token in text for token in ('mmap+', '__munmap+', '__mprotect+', '__prctl_time64+')):
        return 'mapping_system_call'
    if any(token in text for token in ('pwrite+', 'storage::pwrite(', 'storage::fsync(')):
        return 'other_direct_write_or_sync'
    return 'other'


def summarize(directory):
    metadata = json.loads((directory/'metadata.json').read_text())
    scheduler = json.loads((directory/'scheduler.json').read_text())
    summary = json.loads((directory/'summary.json').read_text())
    tids = sorted({row['tid'] for row in scheduler['stacks']
        if any('MergePartition' in frame or 'ScatterStreamingProducerBlock' in frame
               for frame in row['user_symbols'])})
    states = {key: sum(scheduler['threads'][str(tid)][key] for tid in tids)/1e9
              for key in ('running', 'blocked', 'runnable', 'unknown')}
    per_thread = {str(tid): {key: scheduler['threads'][str(tid)][key]/1e9
                 for key in states} for tid in tids}
    sample_factor = metadata['stack_sample_one_in']
    categories = collections.defaultdict(collections.Counter)
    sites = collections.defaultdict(collections.Counter)
    for row in scheduler['stacks']:
        if row['tid'] not in tids:
            continue
        group = category(row['user_symbols'])
        short_frames = tuple(frame for frame in row['user_symbols']
            if 'MergePartition(' not in frame and 'CompactRuns(' not in frame)
        for target in (categories[group], sites[(group, short_frames)]):
            target['sampled_blocked_seconds'] += row['blocked']/1e9
            target['expanded_blocked_seconds_estimate'] += row['blocked']/1e9*sample_factor
            target['sampled_events'] += row['count']
    wall = metadata['capture_seconds']
    return dict(capture=str(directory), identity=metadata['identity'],
        wall_seconds=wall, producer_tids=tids,
        identification='TIDs with sampled MergePartition or ScatterStreamingProducerBlock frames; full states include all work on these TIDs during the window.',
        producer_seconds=states, producer_equivalent_cpus=states['running']/wall,
        producer_blocked_fraction=states['blocked']/(len(tids)*wall) if tids else None,
        producer_runnable_fraction=states['runnable']/(len(tids)*wall) if tids else None,
        observed_state_fraction=sum(states.values())/(len(tids)*wall) if tids else None,
        per_thread_seconds=per_thread, sample_one_in=sample_factor,
        wait_categories={key: dict(value) for key, value in categories.items()},
        wait_sites=[dict(category=key[0],frames=key[1],**value)
            for key,value in sorted(sites.items(),
                key=lambda item:item[1]['sampled_blocked_seconds'],reverse=True)],
        device={key:summary[key] for key in ('io','average_dispatched_concurrency','depth_max','events')},
        all_native_cpu_equivalent=summary['cpu_equivalent'],
        all_native_runnable_equivalent=summary['runnable_equivalent'],
        diagnostics=metadata['diagnostics'],
        limitations=['Thread state sums are observed totals; stack categories are 1/N random-event estimates and can differ from total blocked time.',
                    'Scatter/condition callsites need verification against each matching binary before assigning a particular mutex/CV owner.',
                    'Different merge input counts, sizes, concurrent work, and body ages preclude treating this summary alone as a controlled speedup measurement.'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('capture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    report = summarize(args.capture)
    output = args.output or args.capture/'producer-wait-attribution.json'
    output.write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps({key:report[key] for key in ('capture','wall_seconds','producer_tids',
        'producer_seconds','producer_equivalent_cpus','producer_blocked_fraction',
        'producer_runnable_fraction','observed_state_fraction','wait_categories')},indent=2))
