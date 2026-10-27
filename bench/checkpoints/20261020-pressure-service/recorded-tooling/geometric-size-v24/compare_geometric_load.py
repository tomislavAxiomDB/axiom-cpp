#!/usr/bin/env python3
"""Read-only, equal-record load comparisons from existing benchmark logs."""
import datetime
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
PATHS = {
    'geometric_v24': ROOT/'ycsb-geometric-size-v24/a5b',
    'linear_v23': ROOT/'ycsb-size-distance-v23-full5b/a5b',
    'before_v23': ROOT/'ycsb-rolling-pressure-5b/a5b',
    'september_rerun': ROOT/'september-control/a5b',
}

def snapshot(packet, target):
    progress = []
    plans = {}
    plan_counts = {}
    residents = {}
    for line in (packet/'run.log').open():
        if line.startswith('Load throughput'):
            break
        match = re.match(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;', line)
        if match:
            stamp, elapsed, count = match.groups()
            progress.append((int(elapsed), int(count), datetime.datetime.fromisoformat(stamp+'+00:00').timestamp()))
            if int(count) >= target:
                break
        match = re.search(r'cooperative-plan out=bucket-(\d+).*?input-work-bytes=(\d+)', line)
        if match:
            out, work = map(int, match.groups())
            tier = 1+(out-32)//8
            plans[tier] = plans.get(tier, 0)+work
            plan_counts[tier] = plan_counts.get(tier, 0)+1
        if 'fold-claim ' in line:
            fields = dict(re.findall(r'([\w-]+)=(\d+)', line))
            if 'resident-pages' in fields:
                tier = int(fields['destination-tier'])
                residents[tier] = residents.get(tier, 0)+int(fields['resident-pages'])*4096
    pair = next(((a,b) for a,b in zip(progress, progress[1:]) if a[1]<target<=b[1]), None)
    if pair is None:
        return {'state':'NOT_REACHED','last_progress':progress[-1] if progress else None}
    a,b = pair
    fraction = (target-a[1])/(b[1]-a[1])
    elapsed = a[0]+fraction*(b[0]-a[0])
    stamp = a[2]+fraction*(b[2]-a[2])
    first = nearest = None
    for line in (packet/'resources.jsonl').open():
        try:
            row = json.loads(line)
        except json.JSONDecodeError:
            continue  # A live final line may not have finished writing.
        if first is None:
            first = row
        if nearest is None or abs(datetime.datetime.fromisoformat(row['utc'].replace('Z','+00:00')).timestamp()-stamp) < abs(datetime.datetime.fromisoformat(nearest['utc'].replace('Z','+00:00')).timestamp()-stamp):
            nearest = row
        if datetime.datetime.fromisoformat(row['utc'].replace('Z','+00:00')).timestamp()>stamp+2:
            break
    rd = (nearest['device_stat'][2]-first['device_stat'][2])*512
    wr = (nearest['device_stat'][6]-first['device_stat'][6])*512
    return {'state':'REACHED','seconds_approx':elapsed,'ops_s_approx':target/elapsed,
            'read_bytes_sampled':rd,'write_bytes_sampled':wr,'total_bytes_sampled':rd+wr,
            'cpu_seconds_sampled':(nearest['cpu_ticks']-first['cpu_ticks'])/os.sysconf('SC_CLK_TCK'),
            'plans_input_bytes_by_destination':plans,'plan_counts_by_destination':plan_counts,
            'resident_fold_input_bytes_by_destination':residents,
            'bracketing_progress':[a,b], 'resource_sample_utc':nearest['utc']}

if __name__ == '__main__':
    target = int(sys.argv[1])
    result = {'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'target_records':target,
              'runs':{name:snapshot(path,target) for name,path in PATHS.items()},
              'caveats':['Progress is interpolated between ten-second reports; I/O uses the nearest one-second resource sample.',
                         'Scheduled merge inputs count payload once, not actual read-plus-write device traffic; cutoff can differ by ten seconds and interleaved logs can omit plans.',
                         'September uses scheduler OFF/FPR2.5%; current versions use scheduler ON/FPR5%.',
                         'Partial-load comparison is not a final performance or whole-run I/O result.']}
    for dest in (ROOT,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')):
        (dest/f'geometric-v24-load-at-{target}.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({name:{k:v[k] for k in ('state','seconds_approx','ops_s_approx','total_bytes_sampled') if k in v} for name,v in result['runs'].items()}))
