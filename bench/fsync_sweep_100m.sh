#!/bin/bash
# WAL FSYNC INTERVAL SWEEP AT 100M -- the largest lever found, and a DURABILITY decision.
#
# WHY THIS KNOB. fio, gated and counterbalanced, showed fsync frequency imposes a read
# CEILING that is insensitive to device state (the arms reproduced to 0.4% across a 2x
# device swing, one on a healthy device and one on a degraded one):
#     no fsync, 300 MiB/s buffered   82,032 iops
#     ~200 fsyncs/s (fdatasync=24)   45,293 / 45,130   <- our WAL's rate at 5ms
#     ~600 fsyncs/s (fdatasync=8)    14,933 / 16,072
# Buffering itself was ~3% and O_DIRECT gained nothing at matched write rate. The fsync is
# the mechanism. AXIOM_WAL_FSYNC_MS (database.cpp:4041) already exists; its own comment says
# "the loss window on power failure is ~= this interval, so changing the shipped value is a
# durability decision for the author, not a performance one." This puts a price on it.
#     5ms  = ~200 fsyncs/s (SHIPPED)      20ms = ~50/s
#    10ms  = ~100/s                       40ms = ~25/s
#
# WHY 100M AND NOT 20M. The device oscillates 2x in read throughput on a ~25-75s cycle with
# ZERO write traffic (45,544-92,547 iops, no trend). A 20M run is ~80s = about one cycle, so
# each arm samples a near-random phase. A 100M run is ~280s = 4-11 cycles, which averages
# over the oscillation. This is the structural fix for the session's unreproducible results.
#
# 8 arms, palindrome-counterbalanced (5,10,20,40,40,20,10,5) so position cancels.
# NOINST = the ship gate. Judged on reads AND writes AND put latency together.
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
# NO BLOCKING GATE. The device oscillates 2x with no trend (45,544-92,547 iops, ~25-75s
# cycle), so a single 10s probe is a random phase sample: gating on ">= 85,000" waits for a
# favourable coin flip, not for recovery, and passing it means nothing. The 280s arm length
# is what actually averages over the oscillation (4-11 cycles per arm).
# Instead: probe BEFORE EACH ARM and record it as a COVARIATE, without blocking. If an arm
# looks anomalous, its starting device phase is on the record next to it.
run() {
    local tag="$1"; local ms="$2"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 5; done
    rm -rf build-noinst/churn-data
    local dev; dev=$(probe)
    echo "=== ARM $tag fsync_ms=$ms dev_probe=${dev}iops $(date +%H:%M:%S)"
    AXIOM_WAL_FSYNC_MS=$ms AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/fs_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
run m5a 5;  run m10a 10; run m20a 20; run m40a 40
run m40b 40; run m20b 20; run m10b 10; run m5b 5
echo "=== FSYNC SWEEP DONE"
python3 - <<'PY'
import re,os,collections
def one(t):
    f=f"bench/results/fs_{t}.log"
    if not os.path.exists(f): return None
    rs=[];ws=[];cd=None;put={}
    for l in open(f,errors="ignore"):
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if 'CHURN put-latency' in l:
            for k in ('p50','p99','p99.9','max'):
                m=re.search(rf'(?<![\d.]){re.escape(k)}=([\d.]+)us',l)
                if m: put[k]=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    if not rs: return None
    s=sorted(rs); q=lambda p: s[min(len(s)-1,int((len(s)-1)*p/100))]
    return dict(t=t,n=len(rs),mr=sum(rs)/len(rs),p25=q(25),p50=q(50),p90=q(90),
                mw=sum(ws)/len(ws),cd=cd,put=put)
order=["m5a","m10a","m20a","m40a","m40b","m20b","m10b","m5b"]
R=[one(t) for t in order]
print("RUN ORDER")
print(f"{'arm':5s} {'win':>4s} {'meanR':>8s} {'p25':>7s} {'p50':>7s} {'p90':>7s} {'meanW':>9s} {'churn_s':>8s} {'put_p50':>8s} {'put_p99':>8s} {'put_p999':>9s}")
for r in R:
    if not r: continue
    p=r['put']
    print(f"{r['t']:5s} {r['n']:4d} {r['mr']:8.0f} {r['p25']:7.0f} {r['p50']:7.0f} {r['p90']:7.0f} {r['mw']:9.0f} "
          f"{str(r['cd']):>8s} {p.get('p50',0):8.3f} {p.get('p99',0):8.2f} {p.get('p99.9',0):9.2f}")
g=collections.defaultdict(list)
for r in R:
    if r: g[r['t'][1:-1]].append(r)
print(f"\nBY FSYNC INTERVAL (n=2 each)   loss window on power failure ~= the interval")
print(f"{'ms':>4s} {'fsync/s':>8s} {'meanR':>9s} {'p50R':>8s} {'meanW':>10s} {'churn_s':>8s} {'put_p99':>9s} {'put_p999':>9s}")
base=None
for ms in ("5","10","20","40"):
    a=g.get(ms,[])
    if len(a)<1: continue
    m=lambda k: sum(x[k] for x in a)/len(a)
    mp=lambda k: sum(x['put'].get(k,0) for x in a)/len(a)
    row=(int(ms),1000//int(ms),m('mr'),m('p50'),m('mw'),m('cd'),mp('p99'),mp('p99.9'))
    print(f"{row[0]:4d} {row[1]:8d} {row[2]:9.0f} {row[3]:8.0f} {row[4]:10.0f} {row[5]:8.1f} {row[6]:9.2f} {row[7]:9.2f}")
    if ms=="5": base=row
if base:
    print(f"\nvs SHIPPED 5ms (reads {base[2]:.0f}, writes {base[4]:.0f}):")
    for ms in ("10","20","40"):
        a=g.get(ms,[])
        if not a: continue
        m=lambda k: sum(x[k] for x in a)/len(a)
        print(f"  {ms:>2s}ms  reads {100*(m('mr')-base[2])/base[2]:+7.2f}%   writes {100*(m('mw')-base[4])/base[4]:+7.2f}%   "
              f"churn {100*(m('cd')-base[5])/base[5]:+6.2f}%   LOSS WINDOW {int(ms)}ms vs 5ms")
PY
