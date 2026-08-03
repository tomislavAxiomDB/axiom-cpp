#!/bin/bash
# CHUNK SIZE SWEEP. Fence resolution is ~23% of at-rest reader CPU and BOTH its costs
# scale with chunk size: the zstd decompress of the chunk's separator stream (paid on
# ~every Get, since the 1-entry cache hits 1/nchunks = 0.2%) and the LINEAR separator walk
# (seps/call = span/2 = 512 today). Shipped default is 1024 valid pages/chunk.
# Screen 1024 / 256 / 64 / 16. Each arm rebuilds its own data (on-disk granularity changes).
# Single arms cannot beat ~6-7% drift, so this finds the SHAPE; the winner gets an ABBA.
set -u
cd /root/axiom-cpp
run() {
    local cp="$1"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM chunk_pages=$cp $(date +%H:%M:%S)"
    AXIOM_CHUNK_PAGES=$cp AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 > "bench/results/cs_${cp}.log" 2>&1
    echo "=== ARM chunk_pages=$cp rc=$? $(date +%H:%M:%S)"
}
for cp in 1024 256 64 16; do run $cp; done
echo "=== CHUNK SWEEP DONE"
python3 - <<'PY'
import re
def stat(cp):
    try: L=open(f"bench/results/cs_{cp}.log",errors="ignore").read().splitlines()
    except OSError: return None
    ph={}
    for l in L:
        m=re.search(r'(post-load|at-rest)-rd ',l)
        if not m: continue
        g=lambda k,d=0.0: (float(re.search(rf'{k}=([\d.]+)',l).group(1)) if re.search(rf'{k}=([\d.]+)',l) else d)
        ph.setdefault(m.group(1),[]).append(dict(r=g('reads/s'),tn=g('t_nondev'),tot=g('tot'),
            qd=g('qd'),pread=g('pread'),sp=g('seps/call'),hit=g('hit%'),nch=g('nchunks'),
            span=g('span/call'),res=g('res'),mib=g('get-rd')))
    # churn-phase window r/s and space amp
    rs=[];amp=None
    for l in L:
        if 'space amp' in l:
            mm=re.search(r'([\d.]+)x',l)
            if mm: amp=float(mm.group(1))
        if '-rd ' in l: continue
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: rs.append(int(mr.group(1)))
    return ph,rs,amp
print(f"{'chunkP':>7s} {'phase':>9s} {'n':>4s} {'reads/s':>8s} {'qd':>4s} {'pread':>7s} {'tot':>7s} {'t_nond':>7s} {'seps':>6s} {'span':>7s} {'nchunks':>8s} {'hit%':>5s}")
for cp in (1024,256,64,16):
    s=stat(cp)
    if not s: print(f"{cp:7d}  (missing)"); continue
    ph,rs,amp=s
    for name in ("post-load","at-rest"):
        R=ph.get(name)
        if not R: continue
        n=len(R); m=lambda k: sum(x[k] for x in R)/n
        print(f"{cp:7d} {name:>9s} {n:4d} {m('r'):8.0f} {m('qd'):4.2f} {m('pread'):7.1f} {m('tot'):7.1f} "
              f"{m('tn'):7.1f} {m('sp'):6.1f} {m('span'):7.1f} {m('nch'):8.0f} {m('hit'):5.1f}")
    if rs:
        print(f"{'':7s} {'churn':>9s} {len(rs):4d} {sum(rs)/len(rs):8.0f}   (mean window r/s; space amp {amp})")
PY
