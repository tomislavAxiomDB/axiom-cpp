"""Report sustained physical/array I/O windows without summing storage layers."""
from pathlib import Path
import bisect
import json
import statistics
import sys

root = Path(sys.argv[1])
report = {}
for label in ('load-5b', 'mixed-5b'):
    file = root / 'results' / (label + '-resources.jsonl')
    if not file.exists():
        continue
    rows = []
    for line in file.open():
        item = json.loads(line)
        rows.append({key: item[key] for key in ('utc', 'monotonic_ns', 'device_stat',
                     'cpu_ticks', 'clock_ticks_per_second', 'system_stat') if key in item} |
                    {'members': item.get('physical_device_stat', {})})
    times = [item['monotonic_ns'] / 1e9 for item in rows]
    phase = {}
    for duration in (10, 30, 60):
        windows = []
        for index, a in enumerate(rows):
            j = bisect.bisect_left(times, times[index] + duration)
            if j == len(rows):
                break
            b = rows[j]
            seconds = times[j] - times[index]
            if seconds > duration + 3:
                continue
            def rates(old, new):
                deltas = [y-x for x, y in zip(old, new)]
                if any(deltas[k] < 0 for k in (0, 2, 4, 6)):
                    return None
                return dict(read_GB_s=deltas[2]*512/seconds/1e9,
                            write_GB_s=deltas[6]*512/seconds/1e9,
                            total_GB_s=(deltas[2]+deltas[6])*512/seconds/1e9,
                            read_IOPS=deltas[0]/seconds, write_IOPS=deltas[4]/seconds)
            io = rates(a['device_stat'], b['device_stat'])
            if io is None:
                continue
            window = dict(start_utc=a['utc'], end_utc=b['utc'], seconds=seconds, **io,
                          process_cpu_equivalents=(b['cpu_ticks']-a['cpu_ticks'])/
                          b['clock_ticks_per_second']/seconds)
            if 'system_stat' in a and 'system_stat' in b:
                old = list(map(int, a['system_stat'].splitlines()[0].split()[1:9]))
                new = list(map(int, b['system_stat'].splitlines()[0].split()[1:9]))
                delta = [y-x for x, y in zip(old, new)]
                window['host_busy_percent'] = 100*(sum(delta)-delta[3]-delta[4]-delta[7])/sum(delta)
                window['host_iowait_percent'] = 100*delta[4]/sum(delta)
            if a['members']:
                window['physical_members'] = {name: rates(values, b['members'][name])
                                               for name, values in a['members'].items()}
            windows.append(window)
        if windows:
            phase[str(duration) + 's'] = dict(
                number_of_overlapping_windows=len(windows),
                median_total_GB_s=statistics.median(x['total_GB_s'] for x in windows),
                highest_bandwidth=sorted(windows, key=lambda x: x['total_GB_s'], reverse=True)[:3],
                highest_read_IOPS=max(windows, key=lambda x: x['read_IOPS']))
    report[label] = phase
output = root / 'analysis' / 'device-windows.json'
output.parent.mkdir(exist_ok=True)
output.write_text(json.dumps(report, indent=2) + '\n')
for phase, windows in report.items():
    for duration, data in windows.items():
        print(phase, duration, json.dumps(data['highest_bandwidth'][0]))
