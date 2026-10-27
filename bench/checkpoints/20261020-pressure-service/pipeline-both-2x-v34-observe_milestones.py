#!/usr/bin/env python3
"""Analyze retained output only. Never query live processes or control a run."""
import bisect, csv, datetime, json, os, re, statistics, time
from pathlib import Path

P = Path(__file__).resolve().parent
CONTROL = Path('/mnt/nvme1/axiom-pressure-service.20261020/pipeline-profile-v32/full5b/a5b')
CANDIDATE = P/'a5b'
HZ = 100
GIB = 1024**3
EXPECTED_CONTROLLER = 2631021
STEPS = [('load_500m','load',500_000_000), ('load_1b','load',1_000_000_000),
         ('load_2500m','load',2_500_000_000), ('load_5b','load',5_000_000_000),
         ('A_1b','run',1_000_000_000)]
MEM_KEYS = ['sequence','unix_ms','elapsed_ms','capture_ms','label','vmrss_before_kib',
    'vmrss_after_kib','vmhwm_kib','physical_rss_kib','rinne_total_rss_kib',
    'axiom_named_total_rss_kib','axiom_trl_topology_rss_kib','glibc_arena_total_rss_kib',
    'memtable_reserved_now','memtable_reserved_peak','cache_pipeline_reserved_now',
    'cache_pipeline_reserved_peak','malloc_inuse','malloc_free','memory_source','full_details_valid']
ROUTE_KEYS = ['sequence','unix_ms','elapsed_ms','exact','physical_accounting_valid',
    'route_memory_accounting_stable','bytes_without_fences','bytes_with_fences',
    'rinne_rss_bytes','topology_allocation_bytes','buffer_cap_bytes','entries',
    'attached_segments','useful_segments','segment_bytes','route_scratch_reserved_bytes',
    'route_scratch_reserved_peak_bytes']
def num(x):
    try: return int(x)
    except (ValueError, TypeError):
        try: return float(x)
        except (ValueError, TypeError): return x
def stamp(x):
    return datetime.datetime.fromisoformat(x.replace('Z','+00:00')).timestamp()
def read_json(path):
    try: return json.loads(path.read_text())
    except (FileNotFoundError, json.JSONDecodeError): return None
class Retained:
    def __init__(self, root):
        self.root=root; self.offsets={}; self.pending={}; self.headers={}
        self.beats={'load':[],'run':[]}; self.phase='load'; self.metrics={}
        self.mem=[]; self.route=[]; self.resource=[]; self.config={}
    def lines(self, name):
        path=self.root/name
        if not path.exists(): return []
        with path.open('rb') as f:
            f.seek(self.offsets.get(name,0)); raw=f.read(); self.offsets[name]=f.tell()
        raw=self.pending.get(name,b'')+raw; parts=raw.split(b'\n');self.pending[name]=parts.pop()
        return [x.decode('utf-8',errors='replace') for x in parts]
    def update(self):
        for line in self.lines('run.log'):
            if line.startswith('AXIOM_CONFIG '): self.config=dict(re.findall(r'(\w+)=([^ ]+)',line))
            metric=re.match(r'^(Load runtime\(sec\)|Load throughput\(ops/sec\)|Run runtime\(sec\)|Run throughput\(ops/sec\)|Run cleanup\(sec\)): (.+)$',line)
            if metric: self.metrics[metric[1]]=float(metric[2])
            if line.startswith('Load runtime(sec):'): self.phase='run'
            m=re.match(r'^(2026-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;',line)
            if m:self.beats[self.phase].append((stamp(m[1].replace(' ','T')+'Z'),int(m[2]),int(m[3])))
        for filename,dest in [('memory-samples.tsv',self.mem),('routing-samples.tsv',self.route)]:
            for line in self.lines(filename):
                parts=line.split('\t')
                if filename not in self.headers:self.headers[filename]=parts;continue
                if len(parts)==len(self.headers[filename]): dest.append({k:num(v) for k,v in zip(self.headers[filename],parts)})
        for line in self.lines('resources.jsonl'):
            try:r=json.loads(line)
            except json.JSONDecodeError:continue
            st=r['device_stat'];self.resource.append({'time':stamp(r['utc']),
                'cpu_seconds':r['cpu_ticks']/HZ,'device_read_bytes':st[2]*512,
                'device_write_bytes':st[6]*512})
    def start(self,phase):
        return statistics.median(t-s for t,s,o in self.beats[phase])
    def target(self,phase,ops):
        b=self.beats[phase]
        if not b or b[-1][2]<ops:return None
        points=[(self.start(phase),0,0)]+b
        idx=bisect.bisect_left([x[2] for x in points],ops)
        lo,hi=points[max(0,idx-1)],points[idx]
        ratio=(ops-lo[2])/max(hi[2]-lo[2],1)
        when=lo[0]+ratio*(hi[0]-lo[0])
        elapsed=when-self.start(phase)
        key='Load runtime(sec)' if phase=='load' else 'Run runtime(sec)'
        exact_seconds=self.metrics.get(key) if ops==b[-1][2] and ops in (5_000_000_000,1_000_000_000) else None
        return {'unix_seconds':when,'estimated_phase_elapsed_seconds':elapsed,
                'native_exact_phase_seconds_if_complete':exact_seconds,
                'heartbeat_bracket':[{'unix_seconds':a,'elapsed_seconds_integer':s,'operations':o} for a,s,o in (lo,hi)]}
    def resource_at(self,when):
        times=[x['time'] for x in self.resource];idx=bisect.bisect_left(times,when)
        lo=self.resource[max(0,idx-1)];hi=self.resource[min(idx,len(times)-1)]
        r=(when-lo['time'])/max(hi['time']-lo['time'],1);r=max(0,min(1,r))
        return {'sample_bracket_seconds':[lo['time'],hi['time']],
                'values':{k:lo[k]+r*(hi[k]-lo[k]) for k in ['cpu_seconds','device_read_bytes','device_write_bytes']}}
    def milestone(self,phase,ops):
        target=self.target(phase,ops)
        if not target or not self.mem or not self.route or not self.resource:return None
        when=target['unix_seconds']; start=self.start(phase)
        if self.resource[-1]['time']<when or self.mem[-1]['unix_ms']/1000<when or self.route[-1]['unix_ms']/1000<when:return None
        rs=self.resource_at(start);re=self.resource_at(when)
        work={k:re['values'][k]-rs['values'][k] for k in rs['values']}
        work['device_read_gib']=work['device_read_bytes']/GIB;work['device_write_gib']=work['device_write_bytes']/GIB
        mem=min(self.mem,key=lambda x:abs(x['unix_ms']/1000-when));route=min(self.route,key=lambda x:abs(x['unix_ms']/1000-when))
        seen=[x for x in self.mem if x['unix_ms']/1000<=when]
        return {'packet':str(self.root),'phase':phase,'operations':ops,'timing':target,
            'phase_resources':work,'resource_start_bracket':rs['sample_bracket_seconds'],
            'resource_end_bracket':re['sample_bracket_seconds'],
            'nearest_memory_sample':{k:mem.get(k) for k in MEM_KEYS},
            'memory_sample_offset_seconds':mem['unix_ms']/1000-when,
            'nearest_routing_sample':{k:route.get(k) for k in ROUTE_KEYS},
            'routing_sample_offset_seconds':route['unix_ms']/1000-when,
            'observed_hwm_until_milestone_kib':max(x['vmhwm_kib'] for x in seen)}

def compare(label,c,b):
    ce=c['timing']['native_exact_phase_seconds_if_complete'] or c['timing']['estimated_phase_elapsed_seconds']
    be=b['timing']['native_exact_phase_seconds_if_complete'] or b['timing']['estimated_phase_elapsed_seconds']
    deltas={k:c['phase_resources'][k]-b['phase_resources'][k] for k in c['phase_resources']}
    return {'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'milestone':label,
        'candidate':c,'control':b,'candidate_vs_control':{
            'elapsed_seconds':ce-be,'elapsed_percent':(ce/be-1)*100,
            'throughput_percent':(be/ce-1)*100,'phase_resource_deltas':deltas,
            'sampled_native_hwm_delta_kib':c['observed_hwm_until_milestone_kib']-b['observed_hwm_until_milestone_kib']},
        'scope':'One candidate versus retained completed full A control. Same frozen v32 binary; both memory settings doubled. P33 interrupted arm excluded. No fresh control. Intermediate observations are not final benchmark outcomes.',
        'measurement_limits':['Milestone operation time is interpolated between native approximately10-second heartbeat counts; final phase elapsed uses native exact summary when available.',
            'CPU/device cumulative counters are interpolated from existing resource records. Device work is device-wide; this observer makes no new capture.',
            'Nearest memory and routing snapshots are non-atomic and may differ in time/geometry. Physical RSS, allocated routing capacity, memtable reservations and cache charges remain distinct.',
            'Observed HWM up to an intermediate milestone is sampled; final wait4 HWM is authoritative only after native exit.']}

control=Retained(CONTROL);control.update();candidate=Retained(CANDIDATE)
done=set();outdir=P/'matched-milestones';outdir.mkdir(exist_ok=True)
for label,_,_ in STEPS:
    if (outdir/(label+'.json')).exists():done.add(label)
last_state=None
print(json.dumps({'observer':'retained-files-only','candidate':str(CANDIDATE),'control':str(CONTROL),'milestones':list(done)}),flush=True)
while True:
    status=read_json(CANDIDATE/'run-status.json') or {}
    if status.get('controller_pid') not in (None,EXPECTED_CONTROLLER):
        raise RuntimeError('Unexpected controller identity; observer refuses continuation.')
    candidate.update()
    if candidate.config:
        differences={k:[control.config.get(k),v] for k,v in candidate.config.items() if control.config.get(k)!=v}
        assert differences=={'memtable_bytes_per_shard':['11960320','23920640'],'memtable_pipeline_budget_bytes':['637534208','1275068416']},differences
    for label,phase,ops in STEPS:
        if label in done:continue
        cm=candidate.milestone(phase,ops)
        if cm:
            bm=control.milestone(phase,ops);assert bm
            report=compare(label,cm,bm);dest=outdir/(label+'.json')
            dest.write_text(json.dumps(report,indent=2)+'\n');done.add(label)
            print(json.dumps({'milestone':label,'file':str(dest),'candidate_vs_control':report['candidate_vs_control']}),flush=True)
    state=status.get('state')
    if state!=last_state:
        print(json.dumps({'run_state':state,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'completed_milestones':sorted(done)}),flush=True);last_state=state
    if state in ['PASS','FAIL','FAILED','STOPPED','CANCELLED']:
        print(json.dumps({'observer_finished':True,'run_state':state,'completed_milestones':sorted(done),'native_result':read_json(CANDIDATE/'native-result.json')}),flush=True)
        break
    time.sleep(30)
