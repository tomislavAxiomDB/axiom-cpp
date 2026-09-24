#!/usr/bin/env python3
"""Read-only validation of the launched candidate's funded flush path."""
import json
import pathlib
import re
import sys


def analyze(text):
    if '[flush-workspace] source=set-reservation fraction=1/1024' not in text:
        raise ValueError('missing funded generation configuration')
    events = []
    for line in text.splitlines():
        if '[axiom-flush-workspace]' not in line:
            continue
        fields = dict(re.findall(r'(\w+)=([^\s]+)', line))
        if not all(key in fields for key in (
                'lanes', 'reserved_bytes', 'limit_bytes', 'required_bytes', 'input_bytes')):
            continue  # Interleaved lines are not proof of a violation.
        entry = {key: int(fields[key]) for key in (
            'lanes', 'reserved_bytes', 'limit_bytes', 'required_bytes', 'input_bytes')}
        if entry['limit_bytes'] != 524288 + entry['reserved_bytes']:
            raise ValueError('allowance does not equal legacy plus reservation')
        if entry['lanes'] and entry['required_bytes'] > entry['limit_bytes']:
            raise ValueError('parallel workspace admitted above its bound')
        events.append(entry)
    rescued = [e for e in events if e['lanes'] >= 2 and e['required_bytes'] > 524288]
    if not rescued:
        raise ValueError('no witnessed parallel flush above the old cutoff')
    return {'validation': 'PASS', 'parseable_events': len(events),
            'parallel_events': sum(e['lanes'] >= 2 for e in events),
            'above_old_cutoff_parallel_events': len(rescued),
            'serial_fallback_events': sum(e['lanes'] == 0 for e in events),
            'max_required_bytes': max(e['required_bytes'] for e in events),
            'max_reserved_bytes': max(e['reserved_bytes'] for e in events),
            'caveat': 'Checks observed admission estimates, not unobserved physical peaks.'}


if __name__ == '__main__':
    print(json.dumps(analyze(pathlib.Path(sys.argv[1]).read_text()), indent=2))
