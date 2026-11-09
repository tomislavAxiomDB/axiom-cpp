from pathlib import Path
from collections import defaultdict
import bisect, json, sys

root=Path(sys.argv[1]); output=root/'results'; analysis=root/'analysis'
samples=[]; epoch=None
for line in (output/'mixed-5b-phases.jsonl').open():
    row=json.loads(line)
    if row['event']=='run_epoch':epoch=row['steady_us']/1e6
    if row['event'] in ('run_sample','run_final'):
        samples.append((row['elapsed_us']/1e6,sum(x['count'] for x in row['slots'][1]['logical'].values())))
assert epoch is not None and samples
samples=sorted(set([(0.0,0),*samples])); times=[t for t,n in samples]
duration=samples[-1][0]
def operations(at):
    i=bisect.bisect_left(times,at)
    if i==0:return samples[0][1]
    if i==len(samples):return samples[-1][1]
    a,b=samples[i-1],samples[i]
    return a[1]+(b[1]-a[1])*(at-a[0])/(b[0]-a[0])
profiles=[]
for p in output.rglob('capture.json'):
    if p.exists():
        d=json.loads(p.read_text());profiles.append((d['start_monotonic_ns']/1e9-epoch,d.get('end_monotonic_ns',d['start_monotonic_ns']+30_000_000_000)/1e9-epoch))
jobs=json.loads((analysis/'jobs.json').read_text())
merges=[(j['start'],j['end']) for j in jobs if 'start' in j and 'end' in j]
def overlaps(a,b,intervals):return any(x<b and y>a for x,y in intervals)
sums=defaultdict(lambda:defaultdict(float)); previous=None
for line in (output/'mixed-5b-resources.jsonl').open():
    row=json.loads(line)
    if previous is None:previous=row;continue
    old=previous;previous=row
    a=old['monotonic_ns']/1e9-epoch;b=row['monotonic_ns']/1e9-epoch
    if not (0<=a<b<=duration and b-a<5):continue
    cpu=(row['cpu_ticks']-old['cpu_ticks'])/row['clock_ticks_per_second']
    assert cpu>=0
    ops=operations(b)-operations(a)
    labels=['measured']
    if not overlaps(a,b,profiles):
        labels+=['unprofiled','merge_active_unprofiled' if overlaps(a,b,merges) else 'quiet_unprofiled']
    for label in labels:
        d=sums[label];d['seconds']+=b-a;d['process_cpu_seconds']+=cpu;d['operations']+=ops
        d['device_read_bytes']+=(row['device_stat'][2]-old['device_stat'][2])*512
        d['device_write_bytes']+=(row['device_stat'][6]-old['device_stat'][6])*512
report={}
for label,d in sums.items():
    report[label]=dict(d,ops_per_second=d['operations']/d['seconds'],
        process_cpu_seconds_per_million_operations=d['process_cpu_seconds']/d['operations']*1e6,
        process_cpu_equivalents=d['process_cpu_seconds']/d['seconds'],
        device_read_GB_per_second=d['device_read_bytes']/d['seconds']/1e9,
        device_write_GB_per_second=d['device_write_bytes']/d['seconds']/1e9)
result={'method':'Process CPU ticks aligned to measured-phase operation counts; operation counts interpolated between adjacent progress samples. Exclude all profiling windows. Quiet/merge split follows completed compaction phase intervals. Includes foreground and process-owned background threads, excludes kernel work charged outside the process.',
        'duration_seconds':duration,'total_operations':samples[-1][1],'groups':report}
(analysis/'cpu-per-operation.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(report,indent=2))
