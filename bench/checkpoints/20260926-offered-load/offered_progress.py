#!/usr/bin/env python3
"""Bounded read-only live progress, including arrival counts and overload."""
import json
import pathlib
import sys


def progress(root):
    status = root / 'tracked-service.status'
    fields = dict(s.split('=', 1) for s in status.read_text().splitlines() if '=' in s) if status.exists() else {}
    result = dict(root=str(root), state=fields.get('state', 'NOT_STARTED'), status=fields)
    path = root / 'phases.jsonl'
    if not path.exists():
        return result
    with path.open('rb') as f:
        config = json.loads(f.readline())
        end = f.seek(0, 2)
        f.seek(max(0, end - 8 * 1024 * 1024))
        lines = f.read().splitlines()
    samples = []
    for line in lines:
        try:
            item = json.loads(line)
        except (ValueError, UnicodeDecodeError):
            continue
        if item['event'] in ('load_sample', 'load_final', 'offered_sample', 'offered_final'):
            samples.append(item)
        elif item['event'] == 'offered_complete':
            result['complete'] = item
    if not samples:
        return result
    last = samples[-1]
    load = last['event'].startswith('load')
    def seconds(s):
        return s['elapsed_us'] / 1e6 if load else s['elapsed_ns'] / 1e9
    def total(s, metric='completed'):
        return s['slots'][0]['calls'].get('INSERT', {}).get('count', 0) if load else sum(
            o[metric] for slot in s['slots'] for o in slot['ops'].values())
    elapsed = seconds(last)
    result.update(kind='LOAD' if load else 'OFFERED_WORKLOAD', elapsed_s=elapsed,
                  completed=total(last), cumulative_tx_s=total(last)/elapsed if elapsed else 0)
    previous = [s for s in samples if s['event'].startswith('load' if load else 'offered') and
                elapsed - seconds(s) >= 60]
    if previous:
        prior = previous[-1]; dt = elapsed-seconds(prior)
        result.update(recent_seconds=dt, recent_tx_s=(total(last)-total(prior))/dt)
    if not load:
        result.update(offered=total(last, 'offered'), rejected=total(last, 'rejected'), queue_size=last['queue_size'],
             per_phase_completed=[sum(o['completed'] for o in s['ops'].values()) for s in last['slots']],
             current_phase=next((p for p in config['schedule'] if elapsed * 1e6 < p['end_us']), 'DRAIN/CLOSE'))
    return result


if __name__ == '__main__':
    print(json.dumps(progress(pathlib.Path(sys.argv[1])), indent=2))
