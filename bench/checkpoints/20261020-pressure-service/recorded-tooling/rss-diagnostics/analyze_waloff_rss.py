#!/usr/bin/env python3
"""Read existing samples; distinguish measured RSS, charged routing memory, and sampling gaps."""
import ast,bisect,datetime,hashlib,json,pathlib,re
R=pathlib.Path(__file__).resolve().parent
source=(R/'source-v17/third_party/YCSB-cpp/axiom/axiom_db.cc').read_text()
block=source.split('constexpr const char* kRoutingSamplesHeader =',1)[1].split(';',1)[0]
header=''.join(ast.literal_eval(x) for x in re.findall(r'"(?:[^"\\]|\\.)*"',block)).split('\t')
keys=['sequence','unix_ms','elapsed_ms','exact','migration_flips_during_walk','fence_accounting_stable','bucket_metadata_accounting_stable','route_memory_accounting_stable','bytes_without_fences','rinne_rss_bytes','topology_allocation_bytes','route_scratch_reserved_bytes','bucket_metadata_allocation_bytes','bytes_with_fences','entries','accounting_entries','bpe_without_fences','bpe_with_fences','logical_capacity_bytes','staging_entries','retiring_entries','memory_capture_us']
component_keys=['rinne_rss_bytes','topology_allocation_bytes','chunk_segment_allocation_bytes','staging_table_bytes','route_scratch_reserved_bytes','bucket_metadata_allocation_bytes']
def brief(row): return {k:row[k] for k in keys}
def number(x):
    try:return int(x)
    except ValueError:
        try:return float(x)
        except ValueError:return x
def stamp(s):return datetime.datetime.fromisoformat(s).timestamp()*1000
def analyze(name):
    summary=json.loads((R/name).read_text()); packet=pathlib.Path(summary['packet'])
    text=(packet/'run.log').read_text(); lines=text.splitlines()
    rows=[]
    for line in lines:
        if line.startswith('[axiom-routing-sample] '):
            values=line.split(' ',1)[1].split('\t');assert len(values)==len(header),(name,len(values),len(header))
            rows.append(dict(zip(header,map(number,values))))
    assert rows
    timestamps=[row['unix_ms'] for row in rows]
    resources=[json.loads(line) for line in (packet/'resource-samples.jsonl').read_text().splitlines()]
    identity=json.loads((packet/'native-identity.json').read_text())
    resources=[x for x in resources if x['pid']==identity['native_pid']]
    resources=[x for x in resources if timestamps[0]-1000 <= stamp(x['utc']) <= timestamps[-1]+1000]
    observer_covered=bool(resources)
    if not resources:
        resources=[dict(utc=datetime.datetime.fromtimestamp(timestamps[0]/1000,datetime.timezone.utc).isoformat(),rss_kib=0,peak_rss_kib=0)]
    top=max(resources,key=lambda x:x['rss_kib'])
    def nearest(ms):return brief(min(rows,key=lambda x:abs(x['unix_ms']-ms)))
    hwm=max(x['peak_rss_kib'] for x in resources)
    first=next(i for i,x in enumerate(resources) if x['peak_rss_kib']==hwm)
    lo=stamp(resources[first-1]['utc']) if first else timestamps[0]
    hi=stamp(resources[first]['utc'])
    peak_lines=[line for line in lines if line.startswith('[axiom-rss-peak] ')]
    assert len(peak_lines)==1
    internal={k:number(v) for k,v in re.findall(r'(\w+)=([^ ]+)',peak_lines[0])}
    stable=[row for row in rows if row['exact']==1 and row['accounting_entries']>0]
    around=[row for row in rows if lo-1100<=row['unix_ms']<=hi+1100]
    phases=summary['phases']
    after=text[text.rfind('Load throughput(ops/sec):'):]
    run_date=re.search(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) \d+ sec:',after,re.M)
    run_start=datetime.datetime.strptime(run_date[1],'%Y-%m-%d %H:%M:%S').replace(tzinfo=datetime.timezone.utc).timestamp()*1000 if run_date else timestamps[0]+phases['load']['seconds']*1000
    phase=lambda ms:'load' if ms<run_start else 'run/cleanup'
    valid=[row for row in rows if row['physical_accounting_valid']==1]
    result=dict(packet=str(packet),observer_covered=observer_covered,samples=len(rows),stable_samples=len(stable),source_header_sha256=hashlib.sha256(block.encode()).hexdigest(),
        kernel_peak_rss_kib=summary['peak_rss_kib'],observer_max_hwm_kib=hwm,
        observer_peak={**{k:top[k] for k in ['utc','rss_kib','peak_rss_kib']},'phase':phase(stamp(top['utc']))},
        nearest_routing_to_observer_peak=nearest(stamp(top['utc'])),nearest_sample_gap_ms=nearest(stamp(top['utc']))['unix_ms']-stamp(top['utc']),
        hwm_first_seen={'lower_unix_ms':lo,'upper_unix_ms':hi,'phase':phase(hi),'candidate_routing_samples':[brief(x) for x in around]},
        internal_sampled_rss_peak=internal,
        stable_routing_peak=brief(max(stable,key=lambda x:x['bytes_without_fences'])),
        stable_routing_peak_including_fences=brief(max(stable,key=lambda x:x['bytes_with_fences'])),
        largest_observed_routing_unstable_allowed=brief(max(valid,key=lambda x:x['bytes_without_fences'])),
        rinne_resident_peak=brief(max(valid,key=lambda x:x['rinne_rss_bytes'])),
        observed_component_maxima={key:{**brief(max(valid,key=lambda x:x[key])),key:max(x[key] for x in valid)} for key in component_keys},
        final_routing=summary.get('axiom-routing-memory'),
        pipeline=[{k:number(v) for k,v in re.findall(r'([\w-]+)=([^ ]+)',line)} for line in lines if line.startswith('[axiom-memory] ')],
        caution='Routing totals combine actual Rinne RSS with charged topology and reserved scratch, not an exact disjoint RSS decomposition. 1s routing/5s RSS sampling can miss transient peaks; timestamp pairing is approximate. Internal sampled RSS peak has no timestamp and may be below the kernel high-water mark. Unstable routing rows are retained but not accepted as exact extrema. Recycled allocator capacity is not resident memory.')
    if not observer_covered:
        for key in ['observer_peak','observer_max_hwm_kib','nearest_routing_to_observer_peak','nearest_sample_gap_ms','hwm_first_seen']:
            result[key]=None
        result['observer_gap']='Retained observer sampled constructor preflight only; no process-RSS timeline for the measured run. Kernel peak and native routing samples remain available.'
    elif hwm != summary['peak_rss_kib']:
        result['observer_gap']='Observer high-water mark differs from final process high-water mark; exact final peak time is not established.'
    return result
def widening_evidence():
    evidence={}
    for wal,packet_name in [('on','sharing-b-v16.gFXYL9'),('off','waloff-b-v16.vsW81K')]:
        packet=R/'kv/runs'/packet_name
        lines=(packet/'run.log').read_text().splitlines()
        selected={}
        for prefix in ['[trl-lazy-widen-begin] level=4 ', '[trl-active-incoming] level=4 ', '[axiom-routing-level] level=4 ']:
            line_number,line=next((i,line) for i,line in reversed(list(enumerate(lines,1))) if line.startswith(prefix))
            selected[prefix]={'line':line_number,'text':line}
        level={k:number(v) for k,v in re.findall(r'(\w+)=([^ ]+)',selected['[axiom-routing-level] level=4 ']['text'])}
        incoming={k:number(v) for k,v in re.findall(r'([\w-]+)=([^ ]+)',selected['[trl-active-incoming] level=4 ']['text'])}
        assert incoming['bound']==level['entries'] and incoming['target-bsp']==level['bsp']
        assert level['bsp']+level['lookahead']==level['contract_k']==35
        evidence[wal]={'packet':str(packet),'events':selected,'level':level,'incoming':incoming}
    chunk_bytes=136
    old_chunks=evidence['on']['level']['chunks'];new_chunks=evidence['off']['level']['chunks']
    assert old_chunks==2**19 and new_chunks==2**20
    extra_bytes=(new_chunks-old_chunks)*(chunk_bytes+1)
    threshold=extra_bytes*8
    n=evidence['off']['level']['entries']
    return dict(evidence=evidence,chunk_bytes=chunk_bytes,per_chunk_lock_bytes=1,
        cost_model_source='src/trl_map.cpp: MemoryOptimalBitSpacePower',
        cost_model='entries * lookahead_bits + allocated_chunks * sizeof(Chunk) * 8 + chunks * 8; ties prefer more quotient bits',
        transition_quotient_bits=[29,30],threshold_entries=threshold,
        off_entries_above_threshold=n-threshold,off_above_threshold_percent=100*(n/threshold-1),
        extra_table_and_lock_bytes=extra_bytes,model_packed_saving_bytes=n/8,
        model_net_steady_saving_bytes=n/8-extra_bytes,
        conclusion='B OFF crossed the next quotient-width threshold by 0.65%; the larger array alone does not establish waste. It retains the same total hash precision, with one fewer packed bit per entry. Old/new layouts coexist during migration, so transient routing growth is real. This does not attribute the entire process RSS peak difference: the brief peak was not sampled with a simultaneous physical ownership breakdown. The simplified steady cost model is not an exact allocator RSS prediction.')

results={}
letters='abdef' if (R/'kv-waloff-f-v17-summary.json').exists() else 'abde'
for letter in letters:
    for wal,name in [('on',f'kv-sharing-{letter}-v16-summary.json'),('off',f'kv-waloff-{letter}-'+('v17' if letter in 'ef' else 'v16')+'-summary.json')]:
        results[letter.upper()+'-'+wal]=analyze(name)
out=dict(recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),results=results,b_widening=widening_evidence())
(R/'rss-attribution-waloff.json').write_text(json.dumps(out,indent=2)+'\n')
for name,x in results.items():
    print(json.dumps(dict(run=name,observer_covered=x['observer_covered'],observer_gap=x.get('observer_gap'),rss_peak_MiB=x['kernel_peak_rss_kib']/1024,
        hwm_phase=x['hwm_first_seen']['phase'] if x['hwm_first_seen'] else None,
        stable_routing_peak_MiB=x['stable_routing_peak']['bytes_without_fences']/2**20,
        largest_observed_routing_MiB=x['largest_observed_routing_unstable_allowed']['bytes_without_fences']/2**20,
        rinne_resident_peak_MiB=x['rinne_resident_peak']['rinne_rss_bytes']/2**20)))
