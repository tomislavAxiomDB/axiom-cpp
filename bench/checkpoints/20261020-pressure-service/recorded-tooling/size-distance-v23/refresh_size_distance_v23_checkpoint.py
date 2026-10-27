#!/usr/bin/env python3
"""Refresh result records from completed arms; never assign performance acceptance."""
import datetime
import json
from pathlib import Path
from report_size_distance_v23_full import main as report

R = Path(__file__).resolve().parent
S = R/'ycsb-size-distance-v23-full5b'
W = Path('/home/ubuntu/axiom-pressure-service')
DEST = [R, Path('/home/ubuntu/axiom-pressure-service-results.20261020'), W/'bench/checkpoints/20261020-pressure-service']
read = lambda p: json.loads(p.read_text())

report()
comparison = read(R/'size-distance-v23-full5b-comparison.json')
latest = read(R/'latest-axiom-rocks-comparison.json')
now = datetime.datetime.now(datetime.timezone.utc).isoformat()
manifest = read(R/'source-v23-manifest.json')
for row in comparison['rows']:
    cur = row['current']
    if cur is None:
        continue
    packet = Path(cur['packet'])
    result = {key: cur[key] for key in ('ops_s','peak_rss_kib','records','operations','load_ops_s','cleanup_seconds','packet','archive')}
    result.update(state='COMPLETE_VALIDATED_ARCHIVED', reopen='PASS', base_commit=manifest['head'],
                  uncommitted_candidate='size-distance-v23', source_manifest=str(R/'source-v23-manifest.json'),
                  rolling_bottom=True, scheduler='pressure', target_fpr=0.05, wal='off', sharing=True)
    if (packet/'acceptance.json').exists():
        result['acceptance'] = str(packet/'acceptance.json')
        result['state'] += '_ACCEPTED' if read(packet/'acceptance.json')['state']=='ACCEPTED' else ''
    latest['axiom_5b_wal_off_current'][row['workload']] = result
latest['updated_utc'] = now
latest['axiom_5b_wal_off_current_scope'] = 'Latest completed5B results. Full A-F rerun supersedes each earlier A/E gate only after that arm completes validation. See each packet path; uncompleted letters remain pending in full-matrix comparison. PressureON,FPR5%,rollingON,WALOFF,sharingON; other September settings preserved.'
series = read(S/'series-status.json')
handoff = read(R/'size-distance-v23-handoff.json')
handoff.update(utc=now, stage='Full5B A-F '+series['state']+'; current='+str(series.get('current')),
               unresolved='A/E/TX checks accepted. Full-matrix completion='+str(series['completed'])+'. A load is5-6% slower than the matched pre-change run and about10% belowSeptember. Existing phase samples show repeat loadI/O+734GB, workloadI/O-1412GB, whole-runI/O-677GB; load bandwidth4.76->4.96GB/s. Evidence points to compaction moving earlier plus less total work; further load scheduling improvement remains open. No source/configuration change during ordered matrix.')
handoff['load_phase_evidence']=str(R/'size-distance-v23-a-phase-io-comparison.json')
diagnosis = R/'size-distance-v23-load-merge-diagnosis.json'
if diagnosis.exists():
    handoff['latest_user_request'] = 'Determine where and why the size-distance fix increased merge work during loading.'
    handoff['load_merge_diagnosis'] = str(diagnosis)
    handoff['diagnosis_state'] = 'Complete from existing logs; no engine or configuration change. New resident rewrites begin at18.36s. Four smaller L3 runs fill their slots sooner, moving L4-to-L5 promotion from4.96B loaded records to4.08B. The bottom merge and following L3-to-L4 merge now finish during loading. Approximate compaction-class load I/O rises713GB; whole-run compaction I/O falls666GB. The load regression remains unresolved.'
    handoff['unresolved'] += ' Exact merge lineage and integrated compaction counters now substantiate the early rewrites and earlier count-triggered deepening; see load_merge_diagnosis.'
handoff['full_matrix'].update(state=series['state'], completed=series['completed'])
if series['state']=='RUNNING':
    p=S/series['current']
    handoff['active_run']={'packet':str(p),'tracked_status':str(p/'tracked-service.status'),
                           'status':read(p/'run-status.json') if (p/'run-status.json').exists() else None,
                           'native_identity':read(p/'native-identity.json') if (p/'native-identity.json').exists() else None}
else:
    handoff['active_run']=None
handoff['queue']['state']=series['state']
handoff['refresh_script']=str(Path(__file__).resolve())
for dest in DEST:
    (dest/'latest-axiom-rocks-comparison.json').write_text(json.dumps(latest,indent=2)+'\n')
    (dest/'size-distance-v23-handoff.json').write_text(json.dumps(handoff,indent=2)+'\n')
active=W/'bench/checkpoints/20260923-comprehensive-evaluation/ACTIVE.md'
note=f"ACTIVE UPDATE {now}: Full5B A-F state={series['state']}, completed={series['completed']}, current={series.get('current')}. Active identity={handoff['active_run']}. Same queue1682608; configuration/source unchanged; no stop applies. See size-distance-v23-full5b-comparison.csv/json for completed results and size-distance-v23-handoff.json. Continue ordered remaining arms, then review the full comparison and final evidence; no intervening optimization or control. Latest load investigation: {handoff.get('diagnosis_state', 'see handoff')}.\n\n"
active.write_text(note+active.read_text())
