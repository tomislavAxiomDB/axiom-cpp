"""Report completed candidate/control measurements without automatic acceptance."""
import json, re, sys
from pathlib import Path
import candidate_guards as guards

name=sys.argv[1]; assert name in guards.REFERENCES
packet=guards.S/name; reference=Path(sys.argv[2]) if len(sys.argv)>2 else guards.REFERENCES[name]
output=packet/(sys.argv[3] if len(sys.argv)>3 else 'comparison.json')
assert output.parent == packet
candidate=guards.read(packet/'summary.json'); baseline=guards.read(reference/'summary.json')
assert candidate['state']==baseline['state']=='PASS'
report={'candidate':str(packet),'reference':str(reference),'metrics':{},'performance_acceptance':'PENDING_REVIEW','caveat':'Independent single runs; compare full lifecycle and resources, not throughput alone.'}
def metric(label,current,prior):
    current=float(current);prior=float(prior)
    report['metrics'][label]={'candidate':current,'reference':prior,'change_percent':(current/prior-1)*100 if prior else None}
metric('peak_rss_kib',candidate['peak_rss_kib'],baseline['peak_rss_kib'])
if name=='tx':
    report['caveat']=candidate['comparison_caveat']
    metric('committed_s',candidate['committed_s'],baseline['committed_s'])
    for key in ('mean_us','p50_upper_us','p95_upper_us','p99_upper_us','p999_upper_us','max_us'):
        metric('committed_latency_'+key,candidate['measurement']['latency_committed'][key],baseline['measurement']['latency_committed'][key])
    for kind in candidate['measurement']['by_type']:
        current=candidate['measurement']['by_type'][kind];prior=baseline['measurement']['by_type'][kind]
        report.setdefault('by_type',{})[kind]={'candidate':current,'reference':prior}
    def phases(path):
        rows={}
        for line in (path/'diagnostic.jsonl').open():
            row=json.loads(line)
            if row.get('event')=='phase':rows[row['phase']]=row
        return rows
    current=phases(packet);prior=phases(reference)
    metric('load_records_s',current['load']['records']/current['load']['seconds'],prior['load']['records']/prior['load']['seconds'])
    report['phases']={'candidate':current,'reference':prior}
else:
    assert candidate['effective_configuration']==baseline['effective_configuration']
    report['effective_configuration']=candidate['effective_configuration']
    for phase in ('load','run'):
        assert candidate['phases'][phase]['operations']==baseline['phases'][phase]['operations']
        metric(phase+'_ops_s',candidate['phases'][phase]['ops_s'],baseline['phases'][phase]['ops_s'])
    metric('cleanup_seconds',candidate['phases']['run']['cleanup_seconds'],baseline['phases']['run']['cleanup_seconds'])
    def inclusive(s):
        run=s['phases']['run'];return run['operations']/(run['seconds']+run['cleanup_seconds'])
    metric('workload_including_cleanup_ops_s',inclusive(candidate),inclusive(baseline))
    for field in ('bytes_without_fences','bpe_without_fences','physical_routes','route_scratch_reserved_peak_bytes','route_map_transient_reserved_peak_bytes','route_gate_reserved_peak_bytes'):
        metric('routing_'+field,candidate['axiom-routing-memory'][field],baseline['axiom-routing-memory'][field])
    for field in ('query_fpr','mean_false_candidates'):
        metric('routing_'+field,candidate['axiom-routing-fpr'][field],baseline['axiom-routing-fpr'][field])
    def latency(s):
        return {kind:{k:float(v) for k,v in re.findall(r'([\w.]+)=([\d.]+)',body)} for kind,body in re.findall(r'\[([\w-]+): ([^\]]+)\]',s['final_latency_line'])}
    current=latency(candidate);prior=latency(baseline)
    for kind in current:
        for field in ('Avg','99','99.9','99.99','Max'):
            metric(kind+'_latency_us_'+field,current[kind][field],prior[kind][field])
    for scope in ('','reopen-'):
        current=guards.read(packet/(scope+'native-result.json'));prior=guards.read(reference/(scope+'native-result.json'))
        for field in ('elapsed_seconds','user_seconds','system_seconds','peak_rss_kib'):
            metric(scope+'process_'+field,current[field],prior[field])
output.write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report['metrics'],indent=2))
