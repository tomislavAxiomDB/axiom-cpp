#!/usr/bin/env python3
"""Summarize retained A evidence only; no process/device queries or lifecycle actions."""
import csv, datetime, hashlib, json, re, shutil
from pathlib import Path

P = Path(__file__).resolve().parent
BASE = P.parent/'pipeline-profile-v32/full5b/a5b'
CAND = P/'a5b'
COPIES = [Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service'), Path('/home/ubuntu/axiom-pressure-service-results.20261020')]
GIB = 1024**3
def read(p): return json.loads(p.read_text())
def num(v):
    try: return int(v)
    except (ValueError, TypeError):
        try: return float(v)
        except (ValueError, TypeError): return v
def fields(line): return {k:num(v) for k,v in re.findall(r'([\w.-]+)=([^\s\]]+)', line)}
def tags(path, name):
    return [dict(line_number=i, **fields(line)) for i,line in enumerate(path.read_text().splitlines(),1) if line.startswith('['+name+']')]
def latency(line):
    return {op:{k:num(v) for k,v in re.findall(r'([\w.]+)=([^ ]+)', vals)} for op,vals in re.findall(r'\[(READ|UPDATE): ([^\]]+)\]',line)}
def delta(a,b): return {'control':b,'candidate':a,'delta':a-b,'delta_percent':(a/b-1)*100 if b else None}
def resource_endpoints(path):
    rows=[json.loads(line) for line in path.read_text().splitlines()]
    a,b=rows[0],rows[-1]
    return {'source':str(path), 'first_utc':a['utc'],'last_utc':b['utc'], 'covered_seconds':(b['monotonic_ns']-a['monotonic_ns'])/1e9,
            'read_bytes':(b['device_stat'][2]-a['device_stat'][2])*512, 'write_bytes':(b['device_stat'][6]-a['device_stat'][6])*512,
            'cpu_seconds':(b['cpu_ticks']-a['cpu_ticks'])/100, 'scope':'Device-wide counters between retained first/last samples; omit subsecond startup/tail beyond coverage. CPU is sampled, use wait4 for exact whole-process CPU.'}
def memory(path):
    rows=[{k:num(v) for k,v in row.items()} for row in csv.DictReader(path.open(),delimiter='\t')]
    def select(r):
        keep=['sequence','unix_ms','elapsed_ms','capture_ms','label','vmrss_before_kib','vmrss_after_kib','vmhwm_kib','physical_rss_kib','rinne_total_rss_kib','axiom_named_total_rss_kib','axiom_trl_topology_rss_kib','glibc_arena_total_rss_kib','file_backed_rss_kib','special_rss_kib','malloc_arena','malloc_inuse','malloc_free','malloc_arena_vma_gap_bytes','malloc_arena_vma_exact','cache_pipeline_reserved_now','memtable_reserved_now','full_details_valid','routing_buffer_cap_bytes','routing_chunk_segment_allocation_bytes','routing_topology_allocation_bytes','routing_bucket_metadata_allocation_bytes','routing_physical_routes','routing_entries','routing_migrating','routing_staging_entries','routing_retiring_entries']
        out={k:r.get(k) for k in keep}
        out['other_disjoint_physical_rss_kib']=r['physical_rss_kib']-sum(r[k] for k in ['rinne_total_rss_kib','axiom_named_total_rss_kib','glibc_arena_total_rss_kib','file_backed_rss_kib','special_rss_kib'])
        return out
    return {'source':str(path),'terminal':select(rows[-1]),'maximum_classified_physical_sample':select(max(rows,key=lambda r:r['physical_rss_kib']))}
def arm(path):
    s=read(path/'summary.json'); n=read(path/'native-result.json'); r=read(path/'reopen-native-result.json')
    return {'packet':str(path),'summary':s,'native':n,'reopen':r,'status':read(path/'run-status.json'),
      'archive':read(path/'archive.json'),'deletion':read(path/'deletion.json'),
      'configuration':fields(s['effective_configuration']), 'latency_us':latency(s['final_latency_line']),
      'resources':resource_endpoints(path/'resources.jsonl'),'reopen_resources':resource_endpoints(path/'reopen-resources.jsonl'),
      'memory':memory(path/'memory-samples.tsv'),'reopen_memory':memory(path/'reopen-memory-samples.tsv'),
      'native_routing_memory':tags(path/'run.log','axiom-routing-memory'), 'native_routing_fpr':tags(path/'run.log','axiom-routing-fpr'),
      'native_routing_levels':tags(path/'run.log','axiom-routing-level'), 'native_routing_final':tags(path/'run.log','axiom-routing-final'),
      'reopen_routing_memory':tags(path/'reopen-run.log','axiom-routing-memory'), 'reopen_routing_fpr':tags(path/'reopen-run.log','axiom-routing-fpr'),
      'reopen_routing_levels':tags(path/'reopen-run.log','axiom-routing-level'),'reopen_tiers':tags(path/'reopen-run.log','axiom-tiers'),
      'reopen_read_failures':tags(path/'reopen-run.log','axiom-ycsb-read-failures'), 'reopen_governor_settle':tags(path/'reopen-run.log','axiom-governor-settle')}

b=arm(BASE);c=arm(CAND)
assert c['status']['state']==b['status']['state']=='PASS'
diff={k:[b['configuration'].get(k),v] for k,v in c['configuration'].items() if b['configuration'].get(k)!=v}
assert diff=={'memtable_bytes_per_shard':[11960320,23920640],'memtable_pipeline_budget_bytes':[637534208,1275068416]},diff
assert not c['native_routing_memory'] and not c['native_routing_fpr']
assert c['reopen_routing_fpr'][-1]['query_fpr']==0.035683
assert all(row['contract_k']==37 for row in c['reopen_routing_levels'] if row['entries']>0)

metrics={}
for phase in ['load','run']:
    for key in ['seconds','ops_s']:
        metrics[phase+'_'+key]=delta(c['summary']['phases'][phase][key],b['summary']['phases'][phase][key])
for x in [b,c]:
    x['derived']={'A_with_cleanup_ops_s':1e9/(x['summary']['phases']['run']['seconds']+x['summary']['phases']['run']['cleanup_seconds']),
      'cleanup_plus_reopen_seconds':x['summary']['phases']['run']['cleanup_seconds']+x['reopen']['elapsed_seconds'],
      'native_plus_reopen_seconds':x['native']['elapsed_seconds']+x['reopen']['elapsed_seconds'],
      'native_cpu_seconds':x['native']['user_seconds']+x['native']['system_seconds'],
      'native_plus_reopen_cpu_seconds':sum(x[n][k] for n in ['native','reopen'] for k in ['user_seconds','system_seconds']),
      'native_peak_rss_gib':x['native']['peak_rss_kib']/1024**2,
      'reopen_peak_rss_gib':x['reopen']['peak_rss_kib']/1024**2}
for k in c['derived']:metrics[k]=delta(c['derived'][k],b['derived'][k])
for k in ['elapsed_seconds','peak_rss_kib','user_seconds','system_seconds']:
    for phase in ['native','reopen']:metrics[phase+'_'+k]=delta(c[phase][k],b[phase][k])
for k in ['read_bytes','write_bytes','cpu_seconds','covered_seconds']:
    metrics['retained_native_resources_'+k]=delta(c['resources'][k],b['resources'][k])
latency_comparison={op:{k:delta(c['latency_us'][op][k],b['latency_us'][op][k]) for k in ['Avg','90','99','99.9','99.99','Max']} for op in ['READ','UPDATE']}
physical_keys=['physical_rss_kib','rinne_total_rss_kib','axiom_named_total_rss_kib','axiom_trl_topology_rss_kib','glibc_arena_total_rss_kib','other_disjoint_physical_rss_kib','file_backed_rss_kib','special_rss_kib']
memory_comparison={phase:{k:delta(c[phase]['terminal'][k],b[phase]['terminal'][k]) for k in physical_keys} for phase in ['memory','reopen_memory']}
for phase in ['memory','reopen_memory']:
    d=memory_comparison[phase]
    assert d['physical_rss_kib']['delta']==sum(d[k]['delta'] for k in physical_keys if k not in ['physical_rss_kib','axiom_trl_topology_rss_kib'])
    memory_comparison[phase]['allocated_not_physical']={k:delta(c[phase]['terminal'][k],b[phase]['terminal'][k]) for k in ['malloc_inuse','malloc_free','malloc_arena','routing_buffer_cap_bytes','routing_chunk_segment_allocation_bytes','routing_topology_allocation_bytes','routing_bucket_metadata_allocation_bytes']}
reopened_route_comparison={k:delta(c['reopen_routing_memory'][-1][k],b['reopen_routing_memory'][-1][k]) for k in ['physical_routes','distinct_hashes','bytes_without_fences','bytes_with_fences','bpe_without_fences','bpe_with_fences','rinne_rss_bytes','topology_allocation_bytes','topology_malloc_allocation_bytes','buffer_cap_bytes','chunk_segment_allocation_bytes']}
for x in [b,c]:
    rm=x['reopen_routing_memory'][-1]
    assert rm['chunk_segment_allocation_bytes']%557056==0
    x['reopen_segment_count']=rm['chunk_segment_allocation_bytes']//557056

report={'schema':'retained-A-final-comparison-v1','created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),
  'state':'PASS_A_LIFECYCLE_COMPLETE','scope':'One fresh5B load plus1B A operations at both doubled capacities, compared with retained completed1x fullA control. Same frozen v32 binary; no fresh control; P33 interrupted budget-only trial excluded. B-F matrix not completed by this experiment.',
  'configuration_changes':diff,'binary_sha256':read(P/'staging-review.json')['binary_sha256'],
  'configuration_validation':'Native constructor lines differ exactly in the two authorized capacities. Same WALoff, pressure scheduler, cache sharing,5%FPRtarget, rolling, allocator,workers,storage andbinary. Joint pipeline budget is a reservation limit, never an RSS cap.',
  'metrics_candidate_minus_control':metrics,'latency_comparison_us':latency_comparison,
  'physical_memory_comparison_kib':memory_comparison,'separate_reopened_route_comparison':reopened_route_comparison,
  'memory_interpretation':[
    'Authoritative native wait4 peak falls73960KiB (72.2265625MiB), despite charged cache peak rising from254607360B to568623104B. Capacity doubling does not imply totalRSSdoubling.',
    'Final native physical residency is real, but candidate terminal routing state requires reopen; its lower logical geometry/BPE cannot be accepted as a stable native-final routing improvement.',
    'After separate clean reopen, candidate is450184KiB lower at settled physical sample. Topology mappings fall275264KiB and Rinne225564KiB, while glibc-classifiedRSS rises50604KiB; remaining categories reconcile exactly. This is an independent reopened state, not native-peak attribution.',
    'Reopened segment count1560 versus2066, each557056B; packedbuffer allocation5269210400 versus5437156544B. These are live geometry/capacity differences in reconstructed route maps; component allocations must not be added to physicalRSS.',
    'Native transient peak minus final residency differs across runs and is not an exact transient component decomposition. Non-atomic samples and distinct peak times prevent attributing the72.2MiB HWMdifference entirely to a single component.',
    'Other disjoint physical mappings are computed by subtraction. Cache mmap may share or inherit a stack VMA label; no stack-count or allocator-causality claim follows from that label. All final allocator VAgap checks are0/exact1.'
  ],
  'routing_quality':{'target_query_fpr':0.05,'native_candidate_final_fpr':None,'native_candidate_final_bpe':None,
    'native_absence_reason':'Native log explicitly reports rollback-requires-reopen metrics_suppressed=1. No native axioms-routing-fpr or routing-memory record exists; no last stable measured foreground FPR is claimed.',
    'reopened_candidate_query_fpr':0.035683,'reopened_negative_probes':1000000,'reopened_queries_with_candidate':35683,'reopened_false_candidates':37567,
    'reopened_all_live_contract_k':37,'reopened_state':'settled,routing_requires_reopen=0',
    'native_foreground_runs_per_tier':{'control':'2,2,2,5,1,1','candidate':'7,4,2,4,1'},
    'reopened_foreground_runs_per_tier':{'control':'3,2,2,5,1,1','candidate':'8,4,2,4,1'},
    'validation_scope':'Native1BAoperations and separate10000read reopen probe pass with zero not_found/get_error/decode_error. Negative routingFPRprobe tests route candidates, not full data verification. Distincthashes5067126962 identical after reopen.'},
  'terminal_shutdown':{'output_bucket':'bucket-39','planned_input_bytes':937795584,'tasks':8,
    'stop_request_monotonic_ns':3151146596084546,'joined_monotonic_ns':3151146621951458,'stop_request_to_join_ms':(3151146621951458-3151146596084546)/1e6,'logged_whole_shutdown_elapsed_ns':115115146,
    'stop_request_compactions':0,'stop_request_active_work':0,'io_errno':0,'routing_requires_reopen':1,
    'observation':'New bucket39 producer begin/range queue followed terminal stop request. No producer-complete/retirement record for39 precedes join. Existing terminal cancellation preserves durable sources and flags incomplete in-memory routing for reopen; do not call the2.79593s cleanup a fully settled native route map.',
    'source_references':['src/database.cpp:8850 TerminalRouteWindowGuard flags begunroutewindow during terminalstop','src/database.cpp:9342 explicit exact-domain outputrollback also flags reopen','src/compaction.cpp:10485 catches CompactionStopped in range task;10539 rethrows terminalstop before producercomplete','src/database.cpp:7009 worker catches terminalstop','include/io_retry.h:96 terminalstop predicate','third_party/YCSB-cpp/axiom/axiom_db.cc:1948 suppresses terminalroutingmetrics'],
    'path_precision':'Log does not directly name the setter; producer-incomplete trace supports guard-unwind path. No claim that the later exact-domain rollback callback was executed. Reopen results are authoritative for separately reconstructed state.'},
  'full_work_accounting':{'load_stall_retained':True,'stall_evidence':['load-bucket56-merge-observation.json','load-post-bucket56-interval.json'],
    'interpretation':'The complete load timing includes the large bucket56 merge and subsequent50/44/36/32cascade. Native totalCPU is almostflat while device reads/writes and elapsed fall. Fewer rewrites alone is not established as the sole cause of all I/Odifference. A readp99 regresses14.6055%; means and throughput improve.'},
  'historical_september_2x':{'packet':'/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9','load_ops_s':4107240,'load_seconds':1217.36,'A_ops_s':1649930,'A_seconds':606.085,'cleanup_seconds':8.60617,'peak_rss_kib':8668236,'target_fpr':0.05,'measured_query_fpr':0.035683,'live_k':37,'per_shard_bytes':23920640,'pipeline_bytes':1275068416,'wal':'off','rolling_bottom':True,'oversized_fold':True,'cache_sharing':'absent','scheduler':'off','comparator_limit':'Different engine/loader/workspace version, cache sharing absent and pressure scheduler off; historical context only, not matched current control.'},
  'control':b,'candidate':c,'milestones':{p.stem:read(p) for p in sorted((P/'matched-milestones').glob('*.json'))},
  'measurement_limits':['wait4HWM and exactphaseelapsed are authoritative for their process/phase; sampledRSS is not exactpeak attribution.','Device counters are devicewide and retained-sample boundaries omit short unobserved startup/tail; milestones use interpolation.','Reopened routing metrics must be compared to reopened control, not mislabeled native-final.','Single candidate vs retained control has no repeat-run confidence interval.','B-F/E/TX acceptance is outside this A result; root owns later lifecycle.'],
  'root_acceptance_receipt':read(CAND/'acceptance.json')}
out=P/'final-a-comparison.json';out.write_text(json.dumps(report,indent=2)+'\n')
sources=[out,Path(__file__),P/'observe_milestones.py',P/'load-bucket56-merge-observation.json',P/'load-post-bucket56-interval.json']+sorted((P/'matched-milestones').glob('*.json'))
receipts=[]
for dest in COPIES:
    for src in sources:
        name=('matched-milestone-'+src.name) if src.parent.name=='matched-milestones' else src.name
        target=dest/('pipeline-both-2x-v34-'+name)
        shutil.copyfile(src,target)
        digest=hashlib.sha256(src.read_bytes()).hexdigest()
        assert hashlib.sha256(target.read_bytes()).hexdigest()==digest
        receipts.append({'source':str(src),'copy':str(target),'sha256':digest})
(P/'final-a-comparison-copies.json').write_text(json.dumps(receipts,indent=2)+'\n')
print(json.dumps({'report':str(out),'sha256':hashlib.sha256(out.read_bytes()).hexdigest(),'metrics':metrics,'latency':latency_comparison,'copies':len(receipts)},indent=2))
