#!/bin/bash
# THE PAYOFF TEST. The WAL was the only buffered writer; fio measured buffered writeback at
# 156.6 reads/s lost per MiB/s vs O_DIRECT's 12.2 (12.8x). sync_file_range smoothing failed
# (no read gain, +67.9% put p99.9), which ruled out burst TIMING and left the page-cache
# write path itself. AXIOM_WAL_DIRECT=1 makes the WAL O_DIRECT: block-0 header, aligned
# pwrites at tracked offsets, padded partial tail rewritten next flush.
# VERIFIED ALREADY: 2M full verify clean; WAL files grow and every size is a 4096 multiple.
# JUDGE ON BOTH SIDES -- reads AND put latency. The WAL sits behind an 8MB ring so write
# latency should be absorbed, but sync_file_range already showed this path can bite.
set -u
cd /root/axiom-cpp
F=/root/axiom-cpp/fio_frontier_test
probe() {
  fio --name=r --filename=$F --size=4G --rw=randread --bs=4k --direct=1 --ioengine=sync \
      --numjobs=8 --iodepth=1 --runtime=10 --time_based --group_reporting \
      --output-format=json 2>/dev/null | python3 -c "
import json,sys
try: print('%.0f'%json.load(sys.stdin)['jobs'][0]['read']['iops'])
except Exception: print('0')
"
}
echo "=== recovery gate (baseline 95,011)"
for i in $(seq 1 25); do
  v=$(probe); echo "probe $i: $v iops"
  [ "$(python3 -c "print(1 if $v>=88000 else 0)")" = "1" ] && { echo "=== RECOVERED"; break; }
  sleep 150
done
run() {
    local tag="$1"; local d="$2"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/churn-data
    echo "=== ARM $tag direct=$d $(date +%H:%M:%S)"
    AXIOM_WAL_DIRECT=$d AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/dio_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
A(){ run "a$1" 0; }
B(){ run "b$1" 1; }
A 1; B 1; B 2; A 2; A 3; B 3; B 4; A 4
echo "=== WAL DIRECT DONE"
python3 - <<'PY'
import re
def one(t):
    L=open(f"bench/results/dio_{t}.log",errors="ignore").read().splitlines()
    rs=[];ws=[];cd=None;put={}
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if 'CHURN put-latency' in l:
            for k in ('p50','p99','p99.9','max'):
                m=re.search(rf'(?<![\d.]){re.escape(k)}=([\d.]+)us',l)
                if m: put[k]=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    s=sorted(rs)
    q=lambda p: s[min(len(s)-1,int((len(s)-1)*p/100))] if s else 0
    return dict(t=t,mr=sum(rs)/len(rs) if rs else 0,mw=sum(ws)/len(ws) if ws else 0,
                rp10=q(10),rp50=q(50),rp90=q(90),cd=cd,put=put)
order=["a1","b1","b2","a2","a3","b3","b4","a4"]
R=[one(t) for t in order]
print("RUN ORDER  (a = buffered WAL, b = O_DIRECT WAL)")
print(f"{'arm':4s} {'meanR':>8s} {'meanW':>9s} {'rp10':>7s} {'rp50':>7s} {'rp90':>7s} {'churn_s':>8s} {'put_p50':>8s} {'put_p99':>8s} {'put_p999':>9s}")
for r in R:
    p=r['put']
    print(f"{r['t']:4s} {r['mr']:8.0f} {r['mw']:9.0f} {r['rp10']:7.0f} {r['rp50']:7.0f} {r['rp90']:7.0f} "
          f"{str(r['cd']):>8s} {p.get('p50',0):8.3f} {p.get('p99',0):8.2f} {p.get('p99.9',0):9.2f}")
A=[r for r in R if r['t'][0]=='a']; B=[r for r in R if r['t'][0]=='b']
print("\nGROUPS (n=4)   buffered -> O_DIRECT")
for key,lab,sub in (('mr','mean r/s',0),('rp10','read p10',0),('rp50','read p50',0),('rp90','read p90',0),
                    ('mw','mean w/s',0),('cd','churn wall s',0),
                    ('p50','put p50 us',1),('p99','put p99 us',1),('p99.9','put p99.9 us',1)):
    a=[(r['put'].get(key) if sub else r.get(key)) for r in A]
    b=[(r['put'].get(key) if sub else r.get(key)) for r in B]
    a=[x for x in a if x is not None]; b=[x for x in b if x is not None]
    if len(a)<2 or len(b)<2: continue
    ma,mb=sum(a)/len(a),sum(b)/len(b)
    ov="OVERLAP" if (max(min(a),min(b))<=min(max(a),max(b))) else "NO-OVERLAP"
    print(f"  {lab:14s} buf={ma:11.2f} [{min(a):.2f}-{max(a):.2f}]  dio={mb:11.2f} [{min(b):.2f}-{max(b):.2f}]  {100*(mb-ma)/ma if ma else 0:+7.2f}%  {ov}")
h=lambda sl,c: [r['mr'] for r in R[sl] if r['t'][0]==c]
f1a,f1b,f2a,f2b=h(slice(0,4),'a'),h(slice(0,4),'b'),h(slice(4,8),'a'),h(slice(4,8),'b')
print(f"\n  reads first half:  {100*(sum(f1b)/len(f1b)-sum(f1a)/len(f1a))/(sum(f1a)/len(f1a)):+.2f}%")
print(f"  reads second half: {100*(sum(f2b)/len(f2b)-sum(f2a)/len(f2a))/(sum(f2a)/len(f2a)):+.2f}%")
PY
