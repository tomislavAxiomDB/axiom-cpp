#!/usr/bin/python3
"""Existing achieved bandwidth at similar read/write byte mix, not a calibration ceiling."""
import collections,json,pathlib,re,statistics
R=pathlib.Path(__file__).resolve().parent.parent;out={}
for name,base in [('september','september-control'),('v29','ycsb-partition-result-alignment-v29'),('v30','ycsb-memtable-capacity-v30'),('v31','ycsb-profiling-v31')]:
 p=R/base/'a5b';txt=(p/'run.log').read_text();m=re.search(r'Load runtime\(sec\): ([0-9.]+)',txt);duration=float(m[1]) if m else None
 rows=[json.loads(l) for l in (p/'resources.jsonl').open()];windows=[];first=rows[0]['monotonic_ns']
 for i,a in enumerate(rows):
  j=i+1
  while j<len(rows) and rows[j]['monotonic_ns']-a['monotonic_ns']<10e9:j+=1
  if j==len(rows):break
  b=rows[j];dt=(b['monotonic_ns']-a['monotonic_ns'])/1e9;elapsed=(b['monotonic_ns']-first)/1e9
  if duration and elapsed>duration-5:continue
  aa=a['device_stat'];bb=b['device_stat'];rd=(bb[2]-aa[2])*512/dt;wr=(bb[6]-aa[6])*512/dt
  if rd+wr<=0:continue
  windows.append(dict(start_utc=a['utc'],end_utc=b['utc'],start_mono=a['monotonic_ns'],end_mono=b['monotonic_ns'],seconds=dt,read_GBs=rd/1e9,write_GBs=wr/1e9,total_GBs=(rd+wr)/1e9,read_fraction=rd/(rd+wr),cpu_equivalent=(b['cpu_ticks']-a['cpu_ticks'])/100/dt))
 same=[r for r in windows if .45<=r['read_fraction']<=.55]
 out[name]=dict(packet=str(p),load_duration_used=duration,load_end_exclusion_seconds=5,windows_45_to_55_percent_read=len(same),median_combined_GBs=statistics.median(r['total_GBs'] for r in same) if same else None,highest_10s_windows=sorted(same,key=lambda r:r['total_GBs'],reverse=True)[:10])
(R/'profiling-v31/device-existing-envelope.json').write_text(json.dumps(out,indent=2)+'\n')
for n,r in out.items():print(n,r['load_duration_used'],r['windows_45_to_55_percent_read'],r['median_combined_GBs'],r['highest_10s_windows'][0]['total_GBs'])
