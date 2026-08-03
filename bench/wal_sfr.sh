#!/bin/bash
# Does smoothing WAL writeback recover the reads that buffered bursts cost us?
# fio measured buffered writeback at 156.6 reads/s lost per MiB/s vs O_DIRECT's 12.2 (12.8x).
# Our WAL is the only buffered writer (src/wal.cpp open(), no O_DIRECT) and runs 195-264 MiB/s
# at high write rates. AXIOM_WAL_SFR=1 calls sync_file_range(SYNC_FILE_RANGE_WRITE) on each
# flushed range so writeback drains continuously instead of bursting at fsync.
# JUDGED ON BOTH SIDES: r/s AND the CHURN put-latency histogram. A write-path change that
# buys reads with put latency is a regression wearing a win's clothes.
# 8 arms A B B A A B B A, noinst, device gated to baseline first.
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
    local tag="$1"; local sfr="$2"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/churn-data
    echo "=== ARM $tag sfr=$sfr $(date +%H:%M:%S)"
    AXIOM_WAL_SFR=$sfr AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/sfr_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
A(){ run "a$1" 0; }
B(){ run "b$1" 1; }
A 1; B 1; B 2; A 2; A 3; B 3; B 4; A 4
echo "=== WAL SFR DONE"
python3 - <<'PY'
import re
def one(t):
    L=open(f"bench/results/sfr_{t}.log",errors="ignore").read().splitlines()
    rs=[];ws=[];cd=None;lat={}
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if 'CHURN put-latency' in l:
            for k in ('p50','p99','p99.9','max'):
                m=re.search(rf'{re.escape(k)}=([\d.]+)us',l)
                if m: lat[k]=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    s=sorted(rs)
    return dict(t=t,mr=sum(rs)/len(rs) if rs else 0,mw=sum(ws)/len(ws) if ws else 0,
                p10=s[len(s)//10] if s else 0,p50=s[len(s)//2] if s else 0,cd=cd,**lat)
order=["a1","b1","b2","a2","a3","b3","b4","a4"]
R=[one(t) for t in order]
print("RUN ORDER (a=sfr off, b=sfr on)")
print(f"{'arm':4s} {'meanR':>8s} {'meanW':>9s} {'p10R':>7s} {'churn_s':>8s} {'put_p50':>8s} {'put_p99':>9s} {'put_p999':>10s}")
for r in R:
    print(f"{r['t']:4s} {r['mr']:8.0f} {r['mw']:9.0f} {r['p10']:7.0f} {str(r['cd']):>8s} "
          f"{r.get('p50',0):8.3f} {r.get('p99',0):9.3f} {r.get('p99.9',0):10.3f}")
A=[r for r in R if r['t'][0]=='a']; B=[r for r in R if r['t'][0]=='b']
print("\nGROUPS (n=4)   READS should rise, PUT LATENCY must not")
for k,lab in (('mr','mean r/s'),('mw','mean w/s'),('p10','p10 r/s'),('cd','churn wall s'),
              ('p50','put p50 us'),('p99','put p99 us'),('p99.9','put p99.9 us')):
    a=[r.get(k) for r in A if r.get(k) is not None]; b=[r.get(k) for r in B if r.get(k) is not None]
    if len(a)<2 or len(b)<2: continue
    ma,mb=sum(a)/len(a),sum(b)/len(b)
    ov="OVERLAP" if (max(min(a),min(b))<=min(max(a),max(b))) else "NO-OVERLAP"
    print(f"  {lab:14s} off={ma:11.2f} [{min(a):.2f}-{max(a):.2f}]  on={mb:11.2f} [{min(b):.2f}-{max(b):.2f}]  {100*(mb-ma)/ma if ma else 0:+7.2f}%  {ov}")
h1a=[r['mr'] for r in R[:4] if r['t'][0]=='a']; h1b=[r['mr'] for r in R[:4] if r['t'][0]=='b']
h2a=[r['mr'] for r in R[4:] if r['t'][0]=='a']; h2b=[r['mr'] for r in R[4:] if r['t'][0]=='b']
if h1a and h1b and h2a and h2b:
    print(f"\n  reads first half:  {100*(sum(h1b)/len(h1b)-sum(h1a)/len(h1a))/(sum(h1a)/len(h1a)):+.2f}%")
    print(f"  reads second half: {100*(sum(h2b)/len(h2b)-sum(h2a)/len(h2a))/(sum(h2a)/len(h2a)):+.2f}%")
PY
