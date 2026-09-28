#!/usr/bin/env python3
"""Bounded read-only progress for a continuously open five-phase trial."""
import json
import pathlib
import sys


def main(root):
    status_path = root / 'tracked-service.status'
    status = dict(line.split('=', 1) for line in status_path.read_text().splitlines() if '=' in line) if status_path.exists() else {}
    path = root / 'phases.jsonl'
    result = {'root': str(root), 'state': status.get('state', 'NOT_STARTED'), 'status': status}
    if not path.exists():
        return result
    with path.open('rb') as f:
        config = json.loads(f.readline())
        size = f.seek(0, 2)
        f.seek(max(0, size - 2 * 1024 * 1024))
        lines = f.read().splitlines()
    samples = []
    for line in lines:
        try:
            item = json.loads(line)
        except (ValueError, UnicodeDecodeError):
            continue
        if item['event'] in ('load_sample', 'run_sample', 'load_final', 'run_final'):
            samples.append(item)
        if item['event'] == 'complete':
            result['complete'] = item
    if not samples:
        return result
    latest = samples[-1]
    load = latest['event'].startswith('load')
    def total(sample):
        if load:
            return sample['slots'][0]['calls'].get('INSERT', {}).get('count', 0)
        return sum(c['count'] for s in sample['slots'][1:] for op, c in s['logical'].items() if not op.endswith('FAILED'))
    seconds = latest['elapsed_us'] / 1e6
    done = total(latest)
    result.update(kind='LOAD' if load else 'WORKLOAD', seconds=seconds,
                  completed=done, cumulative_tx_s=done / seconds if seconds else 0)
    eligible = [s for s in samples if s['event'].startswith('load' if load else 'run') and
                latest['elapsed_us'] - s['elapsed_us'] >= 60000000]
    if eligible:
        previous = eligible[-1]
        dt = (latest['elapsed_us'] - previous['elapsed_us']) / 1e6
        result.update(recent_seconds=dt, recent_tx_s=(done - total(previous)) / dt)
    if not load:
        result['current_phase'] = next((p for p in config['schedule'] if latest['elapsed_us'] < p['end_us']), 'DRAIN/CLOSE')
        result['per_phase_completed'] = [sum(c['count'] for op, c in s['logical'].items() if not op.endswith('FAILED'))
                                         for s in latest['slots'][1:]]
    return result


if __name__ == '__main__':
    print(json.dumps(main(pathlib.Path(sys.argv[1])), indent=2))
