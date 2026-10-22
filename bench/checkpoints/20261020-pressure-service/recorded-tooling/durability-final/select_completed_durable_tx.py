#!/usr/bin/env python3
"""Select among completed durable TX results after v22 has been preserved."""
from pathlib import Path
import datetime, hashlib, json, subprocess, time
r=Path(__file__).resolve().parent
out=Path('/home/ubuntu/axiom-pressure-service-results.20261020')
checkpoint=Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')
state_path=r/'durable-tx-selection-status.json'
state={'state':'WAITING_FOR_V22_PRESERVATION','scope':'Select and record only; cannot stop a run, edit engine source, commit, or launch benchmarks.'}
def save():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 state_path.write_text(json.dumps(state,indent=2)+'\n')
def digest(p):
 with Path(p).open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
save()
try:
 assert json.loads((r/'durable-tx-finish-select-commit-direction.json').read_text())['state']=='AUTHORIZED_FINISH_SELECT_COMMIT_AND_ADVANCE'
 while True:
  preserved=json.loads((r/'durable-v22-preservation-status.json').read_text())
  assert preserved['state']!='FAILED',preserved
  if preserved['state']=='PRESERVED_REVIEW_REQUIRED':break
  time.sleep(15)
 state['state']='CHECKING_COMPLETED_RESULTS';save()
 rows=[]
 for version in [18,20,21,22]:
  packet=r/f'relational-durable-v{version}'
  result=json.loads((packet/'run-status.json').read_text())
  summary=json.loads((packet/'summary.json').read_text())
  assert result['state']=='PASS' and result['returncode']==0 and result['permission_restore']=='PASS'
  assert summary['state']=='PASS'
  assert subprocess.check_output(['systemctl','--user','show',result['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
  archive=json.loads((packet/'archive.json').read_text())
  assert archive['state']=='VERIFIED' and digest(archive['archive'])==archive['sha256']
  rows.append({'version':version,'packet':str(packet),'committed_s':summary['committed_s'],'peak_rss_kib':summary['peak_rss_kib'],'correctness':'PASS','archive':archive})
 rows.sort(key=lambda row:row['committed_s'],reverse=True)
 winner=rows[0]
 record={'state':'BEST_COMPLETED_RESULT_SELECTED_NOT_COMMITTED','selected':winner,'candidates':rows,
         'basis':'Highest measured throughput among completed, correctness-qualified synchronous candidates. These are single runs with independent compaction timing, not a statistical ranking of algorithms.',
         'authorization':str(r/'durable-tx-finish-select-commit-direction.json'),
         'excluded':{'v19':'Stopped incomplete by user; no full result.'},
         'next':'Finalize selected source with required correctness fixes, qualify the small YCSB namespace adapter, commit, and launch A1B,E1B,5B A-F. No further optimization candidate.',
         'utc':datetime.datetime.now(datetime.timezone.utc).isoformat()}
 for dest in [r,out,checkpoint]:(dest/'durable-tx-selection.json').write_text(json.dumps(record,indent=2)+'\n')
 state.update(state='SELECTED_REVIEW_REQUIRED',selected=winner)
except BaseException as error:
 state.update(state='FAILED',error=repr(error));raise
finally:save()
