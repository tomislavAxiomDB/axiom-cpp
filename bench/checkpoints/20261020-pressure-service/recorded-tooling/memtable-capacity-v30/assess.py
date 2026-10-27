#!/usr/bin/env python3
"""Report the completed capacity trial, keeping the extra-memory cost explicit."""
import collections
import datetime
import json
from pathlib import Path
import re
import statistics
import sys

P=Path(__file__).resolve().parent
R=P.parent
sys.path.insert(0,str(R))
from assess_geometric_v24_kv import completed
from merge_totals import summarize as summarize_merges

def flushes(packet):
    rows=[]
    for line in (packet/'run.log').open():
        if line.startswith('Load throughput'):break
        match=re.search(r'\[axiom-flush-ranges\] (.*)',line)
        if match:
            fields=dict(re.findall(r'([\w-]+)=([^ ]+)',match[1]))
            if all(k in fields for k in ('records','producer_cpu_ns')):
                rows.append((int(fields['records']),int(fields['producer_cpu_ns'])))
    records=sum(r for r,c in rows);cpu=sum(c for r,c in rows)
    return dict(completed_flush_batches=len(rows),completed_flush_records=records,
        median_flush_records=statistics.median(r for r,c in rows),
        common_flush_sizes=collections.Counter(r for r,c in rows).most_common(8),
        producer_cpu_seconds=cpu/1e9,producer_ns_per_record=cpu/records,
        scope='Completed flush reports before load throughput line; a few final load records may flush during A.')

def main():
    candidate=completed(R/'ycsb-memtable-capacity-v30/a5b')
    controls={'same_binary_v29':completed(R/'ycsb-partition-result-alignment-v29/a5b'),
        'september':completed(R/'september-control/a5b',True)}
    for row in [candidate,*controls.values()]:
        row['load_flushes']=flushes(Path(row['packet']))
        row['merge_work']=summarize_merges(Path(row['packet'])/'run.log')
    changes={}
    for name,b in controls.items():
        changes[name]={k:100*(candidate[k]/b[k]-1) for k in
            ('load_ops_s','workload_ops_s','peak_rss_kib','load_workload_cleanup_seconds','cleanup_seconds')}
        changes[name]['whole_native_device_bytes']=100*(candidate['device']['total_bytes']/b['device']['total_bytes']-1)
        for k in ('completed_flush_batches','median_flush_records','producer_cpu_seconds','producer_ns_per_record'):
            changes[name][k]=100*(candidate['load_flushes'][k]/b['load_flushes'][k]-1)
    gap_seconds=controls['same_binary_v29']['load_seconds']-controls['september']['load_seconds']
    result=dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),state='MEASURED_COMPLETE',
        candidate=candidate,controls=controls,change_percent=changes,
        load_time_gap_recovered_fraction=(controls['same_binary_v29']['load_seconds']-candidate['load_seconds'])/gap_seconds,
        capacity_model=json.loads((P/'capacity-model.json').read_text()),
        load_samples=json.loads((R/'memtable-capacity-v30-load-at-5000000000.json').read_text()),
        limitations=['Candidate and v29 use exactly the same binary; only two authorized memtable size/budget settings differ.',
            '608 MiB versus 683.125 MiB pipeline: explicitly more memory, not an equal-memory improvement.',
            'Sharing remains enabled; the added idle pipeline budget can also benefit the cache.',
            'Independent workload random streams and merge timing; single-run changes do not establish statistical significance.',
            'September has pressure scheduler OFF and 2.5% FPR; both current runs have scheduler ON and 5% FPR.',
            'September reopen was omitted at user request; both current runs require successful reopen.',
            'Corrected merge_work is authoritative for parsed plan totals. The earlier load_samples plan counts missed an interleaved v29 L4 log record; both runs completed four load L4 merges. Sampled CPU, device bytes and elapsed time are unaffected.',
            'Merge plans and completions may straddle phase boundaries, and malformed log records leave explicitly reported coverage gaps. Earlier per-job timing joins keyed only by reused bucket IDs are not reliable.',
            'The load-time gap fraction is descriptive arithmetic, not an isolated causal share of all engine changes.'])
    for dest in [P,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
                 Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')]:
        (dest/'memtable-capacity-v30-assessment.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(dict(load_ops_s=candidate['load_ops_s'],workload_ops_s=candidate['workload_ops_s'],
        peak_rss_kib=candidate['peak_rss_kib'],changes=changes,
        load_time_gap_recovered_fraction=result['load_time_gap_recovered_fraction']),indent=2))

if __name__=='__main__':main()
