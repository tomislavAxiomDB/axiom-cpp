#!/bin/bash
# ATTACK THE FLOOR. The 4-point model is t_nondev = 8.4us + 9.5ns*seps + 0.54ns*nchunks,
# validated at two scales (optimum 256 at 20M predicted 234; optimum 128 at 5M predicted
# 117). At the 5M optimum C=128, t_nondev is 9.51us against an 8.4us floor -- the walk and
# chunk-table terms are nearly exhausted, so the FLOOR is now the dominant term.
# The floor is zstd's per-BLOCK Huffman literal-table CONSTRUCTION on the separator stream
# (HUF_readDTableX1_wksp 2.89% + HUF_readStats_body 1.29% of reader CPU) -- per block, not
# per byte, so neither the reused DCtx nor chunk size can reach it.
# AXIOM_SEP_NOHUF=1 emits literals uncompressed so no table is written and the decoder skips
# the rebuild. COST: worse compression on the separator stream -> more metadata bytes.
# Run at BOTH the 5M optimum (128) and the shipped 1024, off vs on, to see whether the
# saving is really fixed-per-decompress (should help at ANY chunk size) or size-dependent.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local cp="$2"; local nh="$3"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag cp=$cp nohuf=$nh $(date +%H:%M:%S)"
    AXIOM_CHUNK_PAGES=$cp AXIOM_SEP_NOHUF=$nh AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 \
      AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 5000000 --churn-ops 1 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 > "bench/results/nh_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
# counterbalanced within each chunk size
run c128_off0 128 0; run c128_on0 128 1; run c128_on1 128 1; run c128_off1 128 0
run c1024_off 1024 0; run c1024_on 1024 1
echo "=== NOHUF TEST DONE"
python3 - <<'PY'
import re,os
def stat(t):
    p=f"bench/results/nh_{t}.log"
    if not os.path.exists(p): return None
    L=open(p,errors="ignore").read().splitlines()
    R=[];amp=None;dsk=None
    for l in L:
        if 'space amp' in l:
            m=re.search(r'([\d.]+)x',l)
            if m: amp=float(m.group(1))
        if 'diskFreeGB' in l:
            m=re.search(r'diskFreeGB=([\d.]+)',l)
            if m: dsk=float(m.group(1))
        m=re.search(r'post-load-rd ',l)
        if not m: continue
        g=lambda k,d=0.0:(float(re.search(rf'{k}=([\d.]+)',l).group(1)) if re.search(rf'{k}=([\d.]+)',l) else d)
        R.append((g('t_nondev'),g('seps/call'),g('nchunks'),g('reads/s'),g('qd'),g('pread')))
    if not R: return None
    n=len(R); m=[sum(x[i] for x in R)/n for i in range(6)]
    return dict(n=n,tn=m[0],sp=m[1],nch=m[2],r=m[3],qd=m[4],pread=m[5],amp=amp,dsk=dsk)
print(f"{'arm':10s} {'n':>4s} {'t_nondev':>9s} {'seps':>7s} {'nchunks':>8s} {'reads/s':>8s} {'qd':>5s} {'pread':>7s} {'space_amp':>10s}")
for t in ("c128_off0","c128_on0","c128_on1","c128_off1","c1024_off","c1024_on"):
    s=stat(t)
    if not s: print(f"{t:10s}  (missing)"); continue
    print(f"{t:10s} {s['n']:4d} {s['tn']:9.2f} {s['sp']:7.1f} {s['nch']:8.0f} {s['r']:8.0f} {s['qd']:5.2f} {s['pread']:7.1f} {str(s['amp']):>10s}")
off=[stat("c128_off0"),stat("c128_off1")]; on=[stat("c128_on0"),stat("c128_on1")]
off=[x for x in off if x]; on=[x for x in on if x]
if off and on:
    mo=sum(x['tn'] for x in off)/len(off); mn=sum(x['tn'] for x in on)/len(on)
    print(f"\nC=128 counterbalanced: t_nondev off={mo:.2f}us on={mn:.2f}us  {100*(mn-mo)/mo:+.2f}%")
    print(f"  model floor is 8.38us; walk+table at C=128 is ~0.86us, so off should be ~9.2us")
    print(f"  if NOHUF works, `on` should drop toward ~5-6us; if it does nothing, floor is NOT the HUF table")
PY
