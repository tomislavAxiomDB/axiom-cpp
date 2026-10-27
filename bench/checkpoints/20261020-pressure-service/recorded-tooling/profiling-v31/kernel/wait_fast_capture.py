#!/usr/bin/python3
import pathlib,re,json,time,subprocess
root=pathlib.Path('/mnt/nvme1/axiom-pressure-service.20261020/profiling-v31');log=root.parent/'ycsb-profiling-v31/a5b/run.log';deadline=time.monotonic()+180
while time.monotonic()<deadline:
 stat=pathlib.Path('/proc/2379937/stat').read_text().rsplit(')',1)[1].split();assert stat[19]=='313429711' and stat[0] not in 'ZX'
 active={};progress=[]
 for l in log.open():
  m=re.search(r'cooperative-plan out=bucket-(\d+)',l)
  if m:active[int(m[1])]=1+(int(m[1])-32)//8
  m=re.search(r'merge bucket-(\d+) phases:',l)
  if m:active.pop(int(m[1]),None)
  m=re.search(r' (\d+) sec: (\d+) operations; \[INSERT:',l)
  if m:progress.append((int(m[1]),int(m[2])))
 rate=(progress[-1][1]-progress[-2][1])/(progress[-1][0]-progress[-2][0]) if len(progress)>1 else 0
 if rate>5e6 and max(active.values(),default=0)<3 and not 2850e6<progress[-1][1]<3150e6:
  (root/'fast-capture-trigger.json').write_text(json.dumps(dict(active=active,progress=progress[-2:],rate=rate),indent=2)+'\n')
  with (root/'load-fast-kernel.stdout').open('w') as out,(root/'load-fast-kernel.stderr').open('w') as err:
   r=subprocess.run(['sudo','-n','/usr/bin/python3',str(root/'capture_kernel.py'),'--pid','2379937','--start-ticks','313429711','--seconds','8','--label','load-fast-kernel','--mode','both','--stack-every','16'],stdout=out,stderr=err)
  print('finished',r.returncode,flush=True);break
 time.sleep(2)
else:print('no eligible fast window',flush=True)
