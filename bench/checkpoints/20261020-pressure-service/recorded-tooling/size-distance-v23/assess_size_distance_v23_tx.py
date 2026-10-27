#!/usr/bin/env python3
"""Compare completed synchronous TX evidence without assigning acceptance."""
import datetime
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent
DESTINATIONS = [ROOT, Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
                Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')]


def read(path):
    return json.loads(path.read_text())


def metrics(packet):
    summary = read(packet / 'summary.json')
    assert summary['state'] == 'PASS'
    status = read(packet / 'run-status.json')
    assert status['state'] == 'PASS' and status['returncode'] == 0
    timestamp = lambda text: datetime.datetime.fromisoformat(text.replace('Z', '+00:00'))
    lifecycle = (timestamp(status['native_finished_utc']) - timestamp(status['started_utc'])).total_seconds()
    phases = {}
    events = []
    for line in (packet / 'diagnostic.jsonl').open():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if event.get('event') == 'phase':
            phases[event['phase']] = event
        elif event.get('event') in ('complete', 'validation', 'stage'):
            events.append(event)
    measure = summary['measurement']
    return {
        'packet': str(packet),
        'committed': measure['committed'],
        'seconds': measure['seconds'],
        'committed_s': measure['committed_s'],
        'peak_rss_kib': summary['peak_rss_kib'],
        'latency_committed': measure['latency_committed'],
        'by_type': {name: {'committed_s': row['committed_s'],
                         'latency_committed': row['latency_committed']}
                    for name, row in measure['by_type'].items()},
        'conflicts': measure['conflicts'],
        'attempts': measure['attempts'],
        'load': phases.get('load'),
        'warmup_committed_s': phases['mixed-warmup']['committed_s'],
        'controller_start_to_native_exit_seconds': lifecycle,
        'lifecycle_scope': 'Includes configuration preflight, load, warmup, measurement, close, model/reopen validation. Excludes subsequent archival and namespace deletion.',
        'completion': summary['complete'],
        'validation_events': events,
    }


def main():
    packet = ROOT / 'relational-durable-v23'
    status = read(packet / 'run-status.json')
    assert status['state'] == 'PASS' and status['returncode'] == 0
    assert status['permission_restore'] == 'PASS'
    current = metrics(packet)
    baseline = metrics(ROOT / 'relational-durable-v22')
    changes = {}
    for key in ('committed_s', 'peak_rss_kib', 'controller_start_to_native_exit_seconds'):
        changes[key + '_percent'] = 100 * (current[key] / baseline[key] - 1)
    changes['latency_percent'] = {
        key: 100 * (current['latency_committed'][key] / baseline['latency_committed'][key] - 1)
        for key in ('mean_us', 'p50_upper_us', 'p95_upper_us', 'p99_upper_us', 'p999_upper_us')
    }
    result = {
        'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'state': 'COMPLETED_EVIDENCE_REQUIRES_REVIEW',
        'candidate': current,
        'baseline': baseline,
        'change': changes,
        'configuration': 'Exact v22 argv/environment/profiles except binary, result paths and fresh namespace. 999561142 initial records, 96 callers, 600s warmup, 1800s measured; WAL ON and synchronous acknowledgement.',
        'source_manifest': str(ROOT / 'source-v23-manifest.json'),
        'configuration_validation': str(packet / 'launch-preflight.jsonl'),
        'interpretation': 'Completed independent runs, not paired transaction streams. Per-type latency histogram values are bucket upper bounds. No automatic acceptance is assigned by this report.',
    }
    content = json.dumps(result, indent=2) + '\n'
    for target in DESTINATIONS:
        (target / 'size-distance-v23-tx-assessment.json').write_text(content)
    print(json.dumps({'candidate': {k: current[k] for k in ('committed_s', 'peak_rss_kib')}, 'change': changes}, indent=2))


if __name__ == '__main__':
    main()
