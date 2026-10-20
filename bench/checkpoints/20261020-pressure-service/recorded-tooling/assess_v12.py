#!/usr/bin/env python3
"""Assess complete frozen candidate evidence without changing acceptance criteria."""
import datetime
import json
import re
from pathlib import Path

root=Path(__file__).resolve().parent
baseline=json.loads((root/'relational-v10-summary.json').read_text())
candidate=json.loads((root/'relational-v12-summary.json').read_text())
assert baseline['effective_configuration']==candidate['effective_configuration']
assert baseline['mixed_profile']==candidate['mixed_profile']

def change(old,new):
    return dict(baseline=old,candidate=new,change_pct=100*(new/old-1))

def facts(data):
    phase=data['phases']['mixed-measurement']
    a=data['resources']['after']
    b=data['resources']['before']
    n=sum(p['committed'] for p in data['phases'].values())
    seconds=sum(p['seconds'] for p in data['phases'].values())
    assert data['complete']['status']=='PASS'
    assert all(data['validation'][stage]['status']=='PASS' for stage in ('loaded','updated','reopened'))
    assert data['phases']['mixed-warmup']['seconds']>=600 and phase['seconds']>=1800
    for name in ('duplicate_route_entries','migration_flips_during_walk','reclamation_errors','stale_probes','obsolete_file_bytes'):
        assert a[name]==0,(name,a[name])
    lines=(Path(data['packet'])/'diagnostic.log').read_text().splitlines()
    jobs=[dict(re.findall(r'([\w-]+)=([^ ]+)',line)) for line in lines if line.startswith('[merge-pace]')]
    jobs=[job for job in jobs if int(job['admitted-bytes'])>0]
    profiles=[dict(re.findall(r'([\w-]+)=([^ ]+)',line)) for line in lines if line.startswith('[tiering] in-band-route profile')]
    complete_profiles=[p for p in profiles if 'total-route-peak-bytes' in p and 'transient-limit-bytes' in p]
    for p in complete_profiles:
        assert int(p['total-route-peak-bytes'])<=int(p['transient-limit-bytes']),p
    return dict(measurement_commits=phase['committed'],measurement_commits_s=phase['committed_s'],
        full_mixed_commits=n,full_mixed_seconds=seconds,full_mixed_commits_s=data['full_mixed_committed_s'],
        warmup_measurement_and_close_commits_s=n/(seconds+data['maintenance']['close']['seconds']),
        mean_us=phase['latency_committed']['mean_us'],p99_us=phase['latency_committed']['p99_upper_us'],
        p999_us=phase['latency_committed']['p999_upper_us'],max_us=phase['latency_committed']['max_us'],
        peak_rss_kib=data['complete']['peak_rss_kib'],routing_bytes=a['routing_bytes_without_fences'],
        routing_bpe_excluding_fences=a['routing_bpe_without_fences'],false_probes=a['false_probes']-b['false_probes'],
        scan_pages_per_scan=(a['scan_pages_read']-b['scan_pages_read'])/(a['scan_calls']-b['scan_calls']),
        close_seconds=data['maintenance']['close']['seconds'],reopen_seconds=data['maintenance']['reopen']['seconds'],
        final_close_seconds=data['maintenance']['final-close']['seconds'],
        final_process_read_bytes=data['maintenance']['final-close']['process_read_bytes'],
        final_process_write_bytes=data['maintenance']['final-close']['process_write_bytes'],
        completed_nonzero_merge_jobs=len(jobs),merge_admitted_payload_bytes=sum(int(j['admitted-bytes']) for j in jobs),
        routing_profiles_within_logged_transient_bound=len(complete_profiles),
        incomplete_routing_profile_log_lines=len(profiles)-len(complete_profiles),
        max_logged_routing_transient_bytes=max(int(p['total-route-peak-bytes']) for p in complete_profiles))

old,new=facts(baseline),facts(candidate)
report=dict(state='SKIPPED_RESIDENT_FIXED_PARENT_PERFORMANCE_OBJECTIVE_UNRESOLVED',
    recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
    configuration_and_mixed_profile_equal=True,
    comparison={k:change(old[k],new[k]) for k in old if old[k]!=0},
    candidate_final_runs_per_tier=candidate['resources']['after']['runs_per_tier'],
    baseline_final_runs_per_tier=baseline['resources']['after']['runs_per_tier'],
    per_type_latency={name:{field:change(baseline['phases']['mixed-measurement']['by_type'][name]['latency_committed'][field],
        candidate['phases']['mixed-measurement']['by_type'][name]['latency_committed'][field])
        for field in ('mean_us','p99_upper_us','p999_upper_us')}
        for name in candidate['phases']['mixed-measurement']['by_type']},
    kv=json.loads((root/'assessment-kv-v12.json').read_text()),
    lifecycle='Normal exit0; loaded, updated and reopened models PASS; full600+1800; no benchmark stop.',
    gates='248 release,42 pressure integration,140 ASan/UBSan, focused macro-off/sanitizer scheduler tests PASS; no allowlist.',
    limitations=[
      'One complete candidate and retained baseline; request interleavings differ. A1.33% observed TX gain is not evidence of a robust broad performance solution.',
      'Including warmup, observed gain is only0.38%. Later geometry changes and a late slow window absorb much of the local fusion saving.',
      'Whole-process peak RSS and terminal routing bytes/BPE are higher; p99.9 and several per-type tails worsen. The user accepted this candidate for commit after those costs were reported; the broader objective is not declared complete.',
      'One baseline route-profile line was interrupted by another logger; its complete bound fields are unavailable. All454 candidate profiles have complete peak/limit fields and satisfy their logged bounds.',
      'TX has no negative-key FPR probe; transaction false probes are not measured FPR.',
      'KV rolling mode is disabled, so the observed15.79% KV gain is not causal evidence for this fusion path.',
      'Historical79.3-80.9k/s TX references use older source and a different image; no fresh OFF control was launched.',
      'Summed merge admitted payload includes completed jobs over the full lifecycle, not measured physical device service.'],
    user_disposition='Accepted current candidate for commit after full results; no additional engine changes or runs authorized by the commit request.',
    remaining_question='Attribute the late mixed2320-2360s collapse (20.5k/s,12.35 CPU cores,about2.97GiB/s device traffic) to its dependency/owner; preserve the immediate fusion fix and do not assume a device ceiling or unavoidable trade-off.')
(root/'assessment-relational-v12.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps({k:report[k] for k in ('state','configuration_and_mixed_profile_equal','comparison')},indent=2))
