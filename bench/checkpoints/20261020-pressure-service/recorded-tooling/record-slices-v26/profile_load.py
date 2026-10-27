#!/usr/bin/env python3
"""One bounded capture at the prior profile's completed-record position."""
import datetime, json, os, re, subprocess, time
from pathlib import Path
P=Path(__file__).resolve().parent;R=P.parent;S=R/'ycsb-record-slices-v26/a5b'
def save(name, value):
 (P/name).write_text(json.dumps(value,indent=2)+'\n')
def tail(path):
 with path.open('rb') as f:
  f.seek(max(0,path.stat().st_size-2000000));return f.read().decode(errors='replace')
started=time.monotonic()
while time.monotonic()-started<7200:
 status=json.loads((S/'run-status.json').read_text()) if (S/'run-status.json').exists() else {}
 if status.get('state') not in (None,'RUNNING'):
  raise RuntimeError('run ended before scheduled load capture')
 if (S/'native-identity.json').exists() and (S/'run.log').exists():
  lines=tail(S/'run.log').splitlines()
  progress=[l for l in lines if re.match(r'\d{4}-\d\d-\d\d .* sec: \d+ operations;',l)]
  if progress:
   line=progress[-1]
   assert '[READ:' not in line, 'workload began before load capture'
   if int(re.search(r'sec: (\d+) operations;',line).group(1))>=3217027155:break
 time.sleep(5)
else:raise TimeoutError('load capture position not reached')
identity=json.loads((S/'native-identity.json').read_text());pid=identity['native_pid']
assert int(Path('/proc',str(pid),'stat').read_text().rsplit(')',1)[1].split()[19])==identity['native_start_ticks']
assert Path('/proc',str(pid),'exe').resolve()==Path('/mnt/ebs-archive/axiom-record-slices-v26-bin/ycsb')
assert not (P/'load-perf.data').exists()
(P/'load-process-maps.txt').write_text(Path('/proc',str(pid),'maps').read_text())
argv=['perf','record','-e','cpu-clock','-F','99','--call-graph','fp','-p',str(pid),'-o',str(P/'load-perf.data'),'--','sleep','10']
save('load-profile-decision.json',{'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'identity':identity,'progress':line,'question':'Did shared pacing-counter and compaction record-emission CPU fall, or did refill locking replace the removed contention?','capture':argv,'comparison':'Existing v25 profile around3.217B records, same10s99Hzcpu-clock/fp; compaction timing may differ. Earlier equal-work resource comparisons precede this capture.','actions':{'refill_lock_hot':'Inspect refill frequency and idle reset before further change.','partition_encoding_hot':'Attribute remaining metadata and payload work.','costs_reduced':'Keep candidate unchanged through A/E/TX validation.'}})
with (P/'load-perf-record.log').open('w') as out:
 q=subprocess.run(argv,stdout=out,stderr=subprocess.STDOUT)
save('load-profile-status.json',{'state':'CAPTURED' if q.returncode==0 else 'CAPTURE_FAILED','returncode':q.returncode,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'note':'Decode/report after native completion; preserve losses and attach failures.'})
