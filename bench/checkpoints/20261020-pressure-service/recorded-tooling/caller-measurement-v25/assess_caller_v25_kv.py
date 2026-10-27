#!/usr/bin/env python3
"""Compare completed caller-timing A/E results without making acceptance automatic."""
import datetime
import json
import sys
from pathlib import Path
from report_device_io_comparison import current, historical

R = Path(__file__).resolve().parent

def completed(packet, historical_reopen_skipped=False):
    row = current(packet, historical_reopen_skipped)
    summary = json.loads((packet/'summary.json').read_text())
    native = json.loads((packet/'native-result.json').read_text())
    phases = summary['phases']
    row.update(load_seconds=phases['load']['seconds'],
               workload_seconds=phases['run']['seconds'],
               cleanup_seconds=phases['run']['cleanup_seconds'],
               load_workload_cleanup_seconds=phases['load']['seconds']+phases['run']['seconds']+phases['run']['cleanup_seconds'],
               native_wait4=native, latency=summary.get('final_latency_line'),
               routing_memory=summary.get('axiom-routing-memory'),
               routing_fpr=summary.get('axiom-routing-fpr'),
               scans=summary.get('axiom-scan'), tiers=summary.get('axiom-tiers'),
               read_failures=summary.get('axiom-ycsb-read-failures'),
               sharing_state=summary['sharing_validation']['state'])
    return row

if __name__ == '__main__':
    arm = sys.argv[1]
    assert arm in ('a5b','e5b')
    packet = R/'ycsb-caller-measurement-v25'/arm
    candidate = completed(packet)
    baselines = {'geometric_v24':completed(R/'ycsb-geometric-size-v24'/arm),
                 'v23_gate':completed(R/'ycsb-size-distance-v23'/arm)}
    if arm == 'a5b':
        baselines.update(v23_full=completed(R/'ycsb-size-distance-v23-full5b/a5b'),
                         before_v23=completed(R/'ycsb-rolling-pressure-5b/a5b'),
                         september_rerun=completed(R/'september-control/a5b',True))
    deltas = {}
    for name, baseline in baselines.items():
        deltas[name] = {key:100*(candidate[key]/baseline[key]-1)
                        for key in ('load_ops_s','workload_ops_s','peak_rss_kib','load_workload_cleanup_seconds')}
        deltas[name]['device_total_bytes'] = 100*(candidate['device']['total_bytes']/baseline['device']['total_bytes']-1)
    result = {'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'scope':'Completed measurement comparison only; acceptance requires reviewing the result.',
              'candidate':candidate,'baselines':baselines,'change_percent':deltas,
              'september_original':historical(arm[0].upper()),
              'caveats':['September uses scheduler OFF/FPR2.5%; current versions use scheduler ON/FPR5%.',
                         'Independent random streams and compaction timing; one run does not establish statistical significance.',
                         'Host device traffic includes native load/workload/cleanup; separate reopen excluded.',
                         'v25 A load included a 5-second hardware-counter attachment and a 10-second 99-Hz stack capture; initial profile formatting also consumed about one logical CPU briefly. See caller-v25-load-investigation.json.',
                         'Historical control reopen was omitted at user request; candidate reopening remains required.']}
    for dest in (R,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')):
        (dest/f'caller-v25-{arm}-assessment.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'workload_ops_s':candidate['workload_ops_s'],'load_ops_s':candidate['load_ops_s'],
                      'peak_rss_kib':candidate['peak_rss_kib'],'change_percent':deltas},indent=2))
