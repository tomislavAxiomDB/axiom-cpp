#!/usr/bin/env python3
from pathlib import Path
import ast, datetime, hashlib, json, shutil
R=Path(__file__).resolve().parent
OLD=R/'ycsb-durability-final';NEW=R/'ycsb-durability-waloff-final'
assert not NEW.exists();NEW.mkdir()
order=['a5b','b5b','c5b','d5b','e5b','f5b']
auth={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'user_direction':'Keep useful WAL-on load performance, measure WAL-off to compare with September 23.','execution':'The running binary cannot switch WAL mode between phases. Retain its completed WAL-on A result, then fresh 5B A-F with WAL off throughout.','authorized_setting_change':{'axiom.disable_wal':[False,True]},'preserved':'All allocator, workers, memory, cache sharing, routing/FPR, compaction, storage, record counts and operation counts.','active_run_stop_authorized':False}
(R/'durability-5b-waloff-direction.json').write_text(json.dumps(auth,indent=2)+'\n')
for name in order:
 old=json.loads((OLD/name/'plan.json').read_text());plan=json.loads(json.dumps(old).replace(str(OLD),str(NEW)))
 dst=NEW/name;dst.mkdir();shutil.copy2(OLD/name/'workload.properties',dst/'workload.properties')
 plan['namespace']='axiom-ycsb-'+name+'-waloff.20261022'
 plan['argv']=[('axiom.storage_namespace='+plan['namespace']) if a.startswith('axiom.storage_namespace=') else a for a in plan['argv']]
 assert not any(a.startswith('axiom.disable_wal=') for a in plan['argv'])
 plan['argv'] += ['-p','axiom.disable_wal=true']
 assert old['expected_configuration'].startswith('AXIOM_CONFIG wal=enabled ')
 plan['expected_configuration']=old['expected_configuration'].replace('AXIOM_CONFIG wal=enabled ','AXIOM_CONFIG wal=disabled ',1)
 plan['wal']='off';plan['acknowledgement']='WAL disabled during load and workload, as authorized for the September 23 comparison.'
 plan['authorization']=str(R/'durability-5b-waloff-direction.json')
 for key in ['records','operations','environment','properties_sha256']:assert plan[key]==old[key],(name,key)
 assert hashlib.sha256((dst/'workload.properties').read_bytes()).hexdigest()==old['properties_sha256']
 (dst/'plan.json').write_text(json.dumps(plan,indent=2)+'\n')
shutil.copy2(OLD/'headroom-evidence.json',NEW/'headroom-evidence.json')
series={'order':order,'records':5000000000,'wal':'off','current_wal_on_run':str(OLD/'a5b'),'authorization':str(R/'durability-5b-waloff-direction.json'),'prerequisite':'Current WAL-on A full completion, model/reopen checks, archive, deletion and permissions restored. Same qualified engine binary.'}
(NEW/'plan.json').write_text(json.dumps(series,indent=2)+'\n')
shutil.copy2(OLD/'tx-review.json',NEW/'tx-review.json')
source=(R/'run_ycsb_durability_final.py').read_text()
source=source.replace("SERIES = R / 'ycsb-durability-final'","SERIES = R / 'ycsb-durability-waloff-final'")
source=source.replace('import sharing_v16_common','import waloff_v16_common as sharing_v16_common')
source=source.replace("wal='on',acknowledgement=plan['acknowledgement']", "wal=plan['wal'],acknowledgement=plan['acknowledgement']")
source=source.replace("unit = f'axiom-ycsb-eval-static-{name}-durability-final.service'", "unit = f'axiom-ycsb-eval-static-{name}-durability-waloff-final.service'")
source=source.replace("'kv-'+name+'-durability-final", "'kv-'+name+'-durability-waloff-final")
source=source.replace("        if position == 0: finish_prior_tx(env)","""        if position == 0:
            prior = R/'ycsb-durability-final/a5b'
            assert json.loads((prior/'run-status.json').read_text())['state'] == 'PASS'
            assert json.loads((prior/'deletion.json').read_text())['state'] == 'PASS'
            receipt = json.loads((prior/'archive.json').read_text())
            assert receipt['state'] == 'VERIFIED' and digest(receipt['archive']) == receipt['sha256']""")
ast.parse(source);(R/'run_ycsb_durability_waloff_final.py').write_text(source)
print('Prepared WAL-off A-F; only authorized WAL setting changed; no launch or engine change.')
