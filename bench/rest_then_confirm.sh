#!/bin/bash
# The throughput conversion of the -8.07us CPU win is the last open question, and it cannot
# be measured now: the device is ~3x degraded (pread 219-259us vs 71-77us this morning).
# gain = dt_nondev/(t_nondev + t_dev), so the SAME CPU saving is worth ~9% at tot=90us and
# ~3% at tot=250us. The chunk-size ABBA already demonstrated this: +7.4% in its first half,
# 0% in its second, on this exact mechanism.
# So: PROBE the device until it returns to baseline, THEN run the definitive ABBA.
# Baseline from this morning: 4KiB sync x8 qd1 = 95,011-95,222 iops, p50 ~67-70us.
# Probe is 10s read-only every 150s -- small enough not to prevent recovery.
set -u
cd /root/axiom-cpp
F=/root/axiom-cpp/fio_frontier_test
probe() {
  fio --name=r --filename=$F --size=4G --rw=randread --bs=4k --direct=1 \
      --ioengine=sync --numjobs=8 --iodepth=1 --runtime=10 --time_based \
      --group_reporting --output-format=json 2>/dev/null | python3 -c "
import json,sys
try:
  d=json.load(sys.stdin)['jobs'][0]['read']
  print('%.0f %.1f' % (d['iops'], d['clat_ns']['percentile']['50.000000']/1000))
except Exception: print('0 0')
"
}
echo '=== device recovery probe (baseline 95,011 iops / p50 ~68us)'
for i in $(seq 1 20); do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  read iops p50 <<< "$(probe)"
  pct=$(python3 -c "print('%.1f'%(100*$iops/95011))")
  echo "probe $i: ${iops} iops  p50 ${p50}us  = ${pct}% of baseline"
  ok=$(python3 -c "print(1 if $iops>=88000 else 0)")
  [ "$ok" = "1" ] && { echo "=== RECOVERED at probe $i"; break; }
  sleep 150
done
echo '=== running definitive ABBA: shipped (1024+huf) vs best (128+nohuf), noinst, churn'
run() {
    local tag="$1"; local cp="$2"; local nh="$3"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/churn-data build-noinst/test-data
    echo "=== ARM $tag cp=$cp nohuf=$nh $(date +%H:%M:%S)"
    AXIOM_CHUNK_PAGES=$cp AXIOM_SEP_NOHUF=$nh AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 \
      AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/fin_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
A(){ run "a$1" 1024 0; }   # shipped
B(){ run "b$1" 128 1; }    # chunk-sized + nohuf
A 1; B 1; B 2; A 2; A 3; B 3; B 4; A 4
echo "=== FINAL ABBA DONE"
python3 - <<'PY'
import re
def pct(v,p):
    if not v: return 0
    i=(len(v)-1)*p/100.0; lo=int(i); hi=min(lo+1,len(v)-1)
    return v[lo]+(v[hi]-v[lo])*(i-lo)
def one(t):
    L=open(f"bench/results/fin_{t}.log",errors="ignore").read().splitlines()
    rs=[];ws=[];cd=None
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    s=sorted(rs)
    return dict(t=t,n=len(rs),mr=sum(rs)/len(rs) if rs else 0,mw=sum(ws)/len(ws) if ws else 0,
                p10=pct(s,10),p50=pct(s,50),p90=pct(s,90),cd=cd)
order=["a1","b1","b2","a2","a3","b3","b4","a4"]
R=[one(t) for t in order]
print("RUN ORDER (a=shipped 1024+huf, b=128+nohuf) -- inspect for first/second half split")
print(f"{'arm':4s} {'win':>3s} {'meanR':>8s} {'meanW':>9s} {'p10':>7s} {'p50':>7s} {'p90':>7s} {'churn_s':>8s}")
for r in R: print(f"{r['t']:4s} {r['n']:3d} {r['mr']:8.0f} {r['mw']:9.0f} {r['p10']:7.0f} {r['p50']:7.0f} {r['p90']:7.0f} {str(r['cd']):>8s}")
A=[r for r in R if r['t'][0]=='a']; B=[r for r in R if r['t'][0]=='b']
print("\nGROUPS (n=4)")
for k,lab in (('mr','mean r/s'),('mw','mean w/s'),('p10','p10 r/s'),('p50','p50 r/s'),('p90','p90 r/s'),('cd','churn wall s')):
    a=[r[k] for r in A if r[k] is not None]; b=[r[k] for r in B if r[k] is not None]
    ma,mb=sum(a)/len(a),sum(b)/len(b)
    ov="OVERLAP" if (max(min(a),min(b))<=min(max(a),max(b))) else "NO-OVERLAP"
    print(f"  {lab:14s} shipped={ma:10.1f} [{min(a):.0f}-{max(a):.0f}]  best={mb:10.1f} [{min(b):.0f}-{max(b):.0f}]  {100*(mb-ma)/ma:+7.2f}%  {ov}")
h1a=[r['mr'] for r in R[:4] if r['t'][0]=='a']; h1b=[r['mr'] for r in R[:4] if r['t'][0]=='b']
h2a=[r['mr'] for r in R[4:] if r['t'][0]=='a']; h2b=[r['mr'] for r in R[4:] if r['t'][0]=='b']
if h1a and h1b and h2a and h2b:
    print(f"\n  first half:  {100*(sum(h1b)/len(h1b)-sum(h1a)/len(h1a))/(sum(h1a)/len(h1a)):+.2f}%")
    print(f"  second half: {100*(sum(h2b)/len(h2b)-sum(h2a)/len(h2a))/(sum(h2a)/len(h2a)):+.2f}%")
PY
