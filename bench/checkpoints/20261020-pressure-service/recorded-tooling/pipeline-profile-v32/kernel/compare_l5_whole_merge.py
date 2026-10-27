#!/usr/bin/python3
"""Compare immutable L5 job phases and retained one-second resource samples."""
import datetime
import importlib.util
import json
from pathlib import Path
import re
import statistics

ROOT = Path(__file__).resolve().parent
R = ROOT.parent.parent
spec = importlib.util.spec_from_file_location('watch_deep_merge', ROOT/'watch_deep_merge.py')
watch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(watch)


def jobs(packet):
    log = watch.MergeLog()
    for text in (packet/'run.log').open():
        log.ingest(text.rstrip('\n'))
        m = re.search(r'elapsed_us=(\d+) phase=(\S+) subject=(bucket-\d+)(?:\s|$)', text)
        if m and m[3] in log.active:
            timestamp = re.search(r'end_mono_us=(\d+)', text)
            log.active[m[3]].setdefault('phases', {})[m[2]] = dict(
                elapsed_seconds=int(m[1])/1e6, end_ns=int(timestamp[1])*1000)
        m = re.search(r'in-band-route profile (bucket-\d+) ', text)
        if m and m[1] in log.active:
            log.active[m[1]]['route_profile'] = {k:float(v) for k,v in
                re.findall(r'([A-Za-z][\w-]*)=([\d.]+)(?:s)?(?=\s|$)', text)}
    candidates = [job for job in log.completed.values()
        if job['destination_tier'] == 5 and job.get('confirmed_inputs') == 2
        and job['input_bytes'] > 100*(1<<30) and 'completion' in job]
    assert len(candidates) == 1, (str(packet), [(x['out'],x['plan_line']) for x in candidates])
    job = candidates[0]
    assert set(job['confirmed_input_ids']) == {x['out'] for x in job['complete_source_runs_at_plan']}
    job['reported_merge_seconds'] = float(re.search(r' total=([\d.]+)',job['completion'])[1])
    job['reported_merge_phases'] = {k:float(v) for k,v in
        re.findall(r'([\w+]+)=([\d.]+)(?=\s|$)', job['completion'])}
    return job


def resource_rows(packet, begin, end):
    selected=[]
    with (packet/'resources.jsonl').open() as source:
        for text in source:
            timestamp=int(re.search(r'"monotonic_ns"\s*:\s*(\d+)',text)[1])
            if timestamp < begin-2_000_000_000:
                continue
            if timestamp > end+2_000_000_000:
                break
            selected.append(json.loads(text))
    return selected


def interval(rows, begin, end, known_producers=None, outer=False):
    if outer:
        first=max((r for r in rows if r['monotonic_ns']<=begin),key=lambda r:r['monotonic_ns'])
        last=min((r for r in rows if r['monotonic_ns']>=end),key=lambda r:r['monotonic_ns'])
    else:
        first=min((r for r in rows if r['monotonic_ns']>=begin),key=lambda r:r['monotonic_ns'])
        last=max((r for r in rows if r['monotonic_ns']<=end),key=lambda r:r['monotonic_ns'])
    before={t['tid']:t for t in first['threads']}
    after={t['tid']:t for t in last['threads']}
    stable=before.keys() & after.keys()
    producers=known_producers or sorted(tid for tid in stable
        if before[tid]['name']==after[tid]['name']=='axiom-part')
    route=sorted(tid for tid in stable if before[tid]['name']==after[tid]['name']=='axiom-route')
    assert len(producers)==8 and len(route)==24, (len(producers),len(route))
    dt=(last['monotonic_ns']-first['monotonic_ns'])/1e9
    def group(tids):
        for tid in tids:
            assert tid in before and tid in after
        cpu=sum(after[t]['cpu_ticks']-before[t]['cpu_ticks'] for t in tids)/100
        runnable=sum(int(after[t]['schedstat'].split()[1])-int(before[t]['schedstat'].split()[1]) for t in tids)/1e9
        return dict(tids=sorted(tids),cpu_seconds=cpu,cpu_equivalent=cpu/dt,
                    runnable_seconds=runnable)
    a,b=first['device_stat'],last['device_stat']
    selected = [r for r in rows if first['monotonic_ns'] <= r['monotonic_ns'] <= last['monotonic_ns']]
    time_counter_discontinuities=[]
    for previous,current in zip(selected,selected[1:]):
        aa,bb=previous['device_stat'],current['device_stat']
        assert all(bb[i] >= aa[i] for i in [0,1,2,4,5,6]), 'Device request/byte counter decreased'
        delta={str(i):bb[i]-aa[i] for i in [3,7,10]}
        if any(x<0 for x in delta.values()):
            time_counter_discontinuities.append(dict(utc=current['utc'],deltas=delta,
                previous_values={str(i):aa[i] for i in [3,7,10]},
                current_values={str(i):bb[i] for i in [3,7,10]}))
    valid_times=not time_counter_discontinuities
    read_bytes=(b[2]-a[2])*512
    write_bytes=(b[6]-a[6])*512
    read_requests=b[0]-a[0]
    write_requests=b[4]-a[4]
    return dict(first_utc=first['utc'],last_utc=last['utc'],seconds=dt,
        begin_offset_seconds=(first['monotonic_ns']-begin)/1e9,
        end_offset_seconds=(last['monotonic_ns']-end)/1e9,
        process_cpu_seconds=(last['cpu_ticks']-first['cpu_ticks'])/100,
        process_cpu_equivalent=(last['cpu_ticks']-first['cpu_ticks'])/100/dt,
        producer_pool=group(producers),route_pool=group(route),
        device=dict(read_bytes=read_bytes,write_bytes=write_bytes,
            total_bytes=read_bytes+write_bytes,read_requests=read_requests,
            write_requests=write_requests,read_GBs=read_bytes/1e9/dt,
            write_GBs=write_bytes/1e9/dt,total_GBs=(read_bytes+write_bytes)/1e9/dt,
            read_mean_us=(b[3]-a[3])*1000/read_requests if valid_times else None,
            write_mean_us=(b[7]-a[7])*1000/write_requests if valid_times else None,
            read_merges=b[1]-a[1],write_merges=b[5]-a[5],
            weighted_request_concurrency=(b[10]-a[10])/1000/dt if valid_times else None,
            time_counters_valid=valid_times,time_counter_discontinuities=time_counter_discontinuities))


arms={}
specifications=[('v29','ycsb-partition-result-alignment-v29',None),
                ('v31','ycsb-profiling-v31',list(range(2379991,2379999))),
                ('v32','ycsb-pipeline-profile-v32',list(range(2465970,2465978)))]
for name,series,producers in specifications:
    packet=R/series/'a5b'
    job=jobs(packet)
    begin=job['producer_begin_ns']
    producer_end=job['producer_complete_ns']
    end=job['phases']['merge-retire-delete']['end_ns']
    rows=resource_rows(packet,begin,end)
    intervals={}
    for label,stop in [('producer_body',producer_end),('body_through_retirement',end)]:
        intervals[label]={kind:interval(rows,begin,stop,producers,outer)
            for kind,outer in [('inside',False),('outside',True)]}
    seconds=[]
    for a,b in zip(rows,rows[1:]):
        if a['monotonic_ns']<begin or b['monotonic_ns']>end:
            continue
        dt=(b['monotonic_ns']-a['monotonic_ns'])/1e9
        aa,bb=a['device_stat'],b['device_stat']
        tt0={t['tid']:t for t in a['threads']}
        tt1={t['tid']:t for t in b['threads']}
        pools=intervals['producer_body']['inside']
        pool_cpu={name:sum(tt1[t]['cpu_ticks']-tt0[t]['cpu_ticks'] for t in pools[name]['tids'])/100
            for name in ['producer_pool','route_pool']}
        seconds.append(dict(utc=b['utc'],body_age_seconds=(b['monotonic_ns']-begin)/1e9,
            dt=dt,read_GBs=(bb[2]-aa[2])*512/1e9/dt,
            write_GBs=(bb[6]-aa[6])*512/1e9/dt,
            total_GBs=((bb[2]-aa[2])+(bb[6]-aa[6]))*512/1e9/dt,
            read_requests=bb[0]-aa[0],write_requests=bb[4]-aa[4],
            producer_cpu_seconds=pool_cpu['producer_pool'],route_cpu_seconds=pool_cpu['route_pool'],
            cpu_equivalent=(b['cpu_ticks']-a['cpu_ticks'])/100/dt))
    arms[name]=dict(packet=str(packet),job=job,intervals=intervals,
        device_one_second_windows=seconds,
        device_one_second_summary=dict(count=len(seconds),
            median_total_GBs=statistics.median(x['total_GBs'] for x in seconds),
            min_total_GBs=min(x['total_GBs'] for x in seconds),
            max_total_GBs=max(x['total_GBs'] for x in seconds)))
report=dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),arms=arms,
    limitations=['Resource intervals are explicitly bracketed inside and outside phase markers; per-thread CPU uses retained10ms counters and runnable time uses schedstat.',
        'Persistent producer and route pools share other work. These are pool totals during the selected merge, not exclusive per-job CPU attribution; source job phases give useful-completion timing.',
        'v29 producer TIDs are identified by stable axiom-part names across the long interval; v31/v32 eight producer identities are independently confirmed by sampled MergePartition stacks.',
        'Device counters cover all nvme2n1 work during the interval, including concurrent load/flush/other merges. One-second windows show phase waves rather than a calibrated device ceiling.',
        'Historical v29/v31 device time counters contain large discontinuities. When any read/write/weighted time counter decreases in a retained one-second interval, all latency/concurrency calculations from those counters are suppressed for the enclosing interval. No guessed wrap correction is applied. Request and byte monotonicity are checked separately.',
        'v31 contains profiling at several times and v32 has one kernel/device/journal capture. Results are diagnostics, not an uninstrumented randomized control.',
        'Source output-record counts are exact completed-job counts. prior_merge_input_bytes are input bytes of the earlier source-building merge, not a claim of exact output-file size.'])
(ROOT/'whole-l5-comparison.json').write_text(json.dumps(report,indent=2)+'\n')
for name,arm in arms.items():
    x=arm['intervals']['producer_body']['inside']
    print(json.dumps(dict(arm=name,input_bytes=arm['job']['input_bytes'],
        total_seconds=arm['job']['reported_merge_seconds'],
        producer_seconds=arm['job']['phases']['merge.producers.complete']['elapsed_seconds'],
        covered_seconds=x['seconds'],process_cpu=x['process_cpu_seconds'],
        producer_cpu=x['producer_pool']['cpu_seconds'],route_cpu=x['route_pool']['cpu_seconds'],
        producer_runnable=x['producer_pool']['runnable_seconds'],
        route_runnable=x['route_pool']['runnable_seconds'],device=x['device']),indent=2))
