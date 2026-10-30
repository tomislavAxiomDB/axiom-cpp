#!/usr/bin/env python3
"""Read-only progress for an existing tracked relational arm."""
import json
from pathlib import Path
import subprocess
import sys
import time

from compare_semantics import PostgresConnection, pq_library


def tail(path, size=262144):
    if not path.exists():
        return []
    with path.open('rb') as stream:
        stream.seek(max(0, path.stat().st_size - size))
        lines = stream.read().decode(errors='replace').splitlines()
    rows = []
    for line in lines:
        try:
            rows.append(json.loads(line))
        except json.JSONDecodeError:
            pass
    return rows


def main():
    packet = Path(sys.argv[1])
    plan = json.loads((packet / 'plan.json').read_text())
    state = json.loads((packet / 'run-status.json').read_text())
    result = {'utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()), 'run': state}
    events = tail(packet / 'run.jsonl')
    relevant = [row for row in events if row.get('event') in ('progress', 'phase', 'mixed-sample', 'failure', 'complete', 'validation', 'maintenance')]
    if relevant:
        current = relevant[-1]
        if current.get('event') == 'mixed-sample':
            result['progress'] = {'monotonic_ns': current['monotonic_ns'], 'stages': [
                {'attempts': sum(item['attempts'] for item in stage.values()),
                 'committed': sum(item['committed'] for item in stage.values())} for stage in current['stages']]}
        else:
            result['progress'] = current
    show = subprocess.run(['systemctl', '--user', 'show', plan['unit'], '-p', 'ControlGroup', '-p', 'MainPID', '-p', 'ActiveState'],
                          capture_output=True, text=True)
    service = dict(line.split('=', 1) for line in show.stdout.splitlines() if '=' in line)
    result['service'] = service
    if service.get('ControlGroup'):
        group = Path('/sys/fs/cgroup') / service['ControlGroup'].lstrip('/')
        memory = dict(line.split() for line in (group / 'memory.stat').read_text().splitlines())
        result['memory_gib'] = {name: int((group / name).read_text()) / 2**30 for name in ('memory.current', 'memory.peak')}
        result['memory_gib'].update(anon=int(memory['anon']) / 2**30, file=int(memory['file']) / 2**30)
        result['memory_events'] = dict(line.split() for line in (group / 'memory.events').read_text().splitlines())
        samples = tail(packet / 'run-resources.jsonl')
        if len(samples) > 1:
            first, last = samples[0], samples[-1]
            elapsed = (last['monotonic_ns'] - first['monotonic_ns']) / 1e9
            a = dict(line.split() for line in first['cpu.stat'].splitlines())
            b = dict(line.split() for line in last['cpu.stat'].splitlines())
            if elapsed > 0:
                result['recent_cpu_cores'] = (int(b['usage_usec']) - int(a['usage_usec'])) / 1e6 / elapsed
                result['cpu_window_seconds'] = elapsed
    if state['engine'] == 'postgresql' and service.get('ActiveState') == 'active':
        connection = None
        try:
            connection = PostgresConnection(pq_library(Path(plan['postgres_root'])), plan['postgres_connection'])
            result['sql_storage_bytes'] = int(connection.execute('SELECT pg_database_size(current_database())')[0][0])
            result['active_loaders'] = int(connection.execute("SELECT count(*) FROM pg_stat_activity WHERE pid<>pg_backend_pid() AND state='active' AND (query LIKE 'SELECT bench_load(%' OR query LIKE 'SELECT bench_load_chunk(%')")[0][0])
        except Exception as error:
            result['sql_observation_error'] = repr(error)
        finally:
            if connection:
                connection.close()
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
