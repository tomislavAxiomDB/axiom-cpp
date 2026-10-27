#!/usr/bin/env python3
"""One bounded capture at the prior profile's completed-record position."""
import datetime, json, os, re, subprocess, time
from pathlib import Path
P=Path(__file__).resolve().parent;R=P.parent;S=R/'ycsb-compaction-buffer-reuse-v27/a5b'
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
   if int(re.search(r'sec: (\d+) operations;',line).group(1))>=3881471827:break
 time.sleep(5)
else:raise TimeoutError('load capture position not reached')
identity=json.loads((S/'native-identity.json').read_text());pid=identity['native_pid']
assert int(Path('/proc',str(pid),'stat').read_text().rsplit(')',1)[1].split()[19])==identity['native_start_ticks']
assert Path('/proc',str(pid),'exe').resolve()==Path('/mnt/ebs-archive/axiom-compaction-buffer-reuse-v27-bin/ycsb')
assert not (P/'load-perf.data').exists()
(P/'load-process-maps.txt').write_text(Path('/proc',str(pid),'maps').read_text())
argv=['sudo','-n','perf','record','--no-buildid-mmap','-e','cpu-clock','-F','99','--call-graph','fp','-p',str(pid),'-o',str(P/'load-perf.data'),'--','sleep','10']
save('load-profile-decision.json',{'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'identity':identity,'progress':line,'question':'Does keeping completed output pages until the SST drain remove the repeatedly measured output-buffer page faults?','capture':argv,'comparison':'Existing v26 profile around3.88B records, same10s99Hzcpu-clock/fp; compaction timing may differ. Equal-record CPU and I/O comparisons precede this capture.','actions':{'output_faults_remain':'Check whether faults are first touch at SST boundaries or unintended per-write discard.','faults_reduced_load_still_slow':'Use remaining critical-path CPU/IO evidence; do not declare load recovered.','load_recovered':'Validate A, E and original synchronous TX before full matrix.'}})
with (P/'load-perf-record.log').open('w') as out:
 q=subprocess.run(argv,stdout=out,stderr=subprocess.STDOUT)
save('load-profile-status.json',{'state':'CAPTURED' if q.returncode==0 else 'CAPTURE_FAILED','returncode':q.returncode,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'note':'Decode/report after native completion; preserve losses and attach failures.'})
