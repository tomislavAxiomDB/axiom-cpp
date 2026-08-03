#!/bin/bash
# 100M head-to-head. axiom's own 100M numbers are already in bench/results/fs_m5a.log etc.
# (shipped config: 5ms fsync, O_DIRECT reads, no block cache).
#
# FOUR ROCKSDB ARMS, because each answers a different question and only the first is a
# like-for-like design comparison:
#   r_matched  --direct 1 --wal-fsync-ms 5   I/O discipline AND durability matched to axiom
#   r_cache    --direct 0 --wal-fsync-ms 5   prices the OS page cache (17GB data, 75GB RAM)
#   r_nofsync  --direct 1 --wal-fsync-ms 0   prices durability, RocksDB's own default
#   r_leveled  --leveled --direct 1 --fsync 5  RocksDB's strongest structure vs our tiering
# Report reads AND writes AND wall TOGETHER: on a shared device a read number alone is
# uninterpretable, which is the trap that caught four separate results tonight.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; shift
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null || pgrep -x rocks_churn >/dev/null; do sleep 5; done
    rm -rf build/rocks-churn
    echo "=== ARM $tag [$*] $(date +%H:%M:%S)"
    ./build/rocks_churn --db /root/axiom-cpp/build/rocks-churn \
        --load 100000000 --churn-ops 100000000 \
        --write-threads 8 --read-threads 8 --bg-jobs 10 \
        --write-buffer-mb 64 --bloom-bits 11.4 --block-cache-mb 8 \
        "$@" > "bench/results/r2_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
run r_matched  --direct 1 --wal-fsync-ms 5
run r_cache    --direct 0 --wal-fsync-ms 5
run r_nofsync  --direct 1 --wal-fsync-ms 0
run r_leveled  --direct 1 --wal-fsync-ms 5 --leveled
echo "=== HEAD2HEAD DONE"
python3 - <<'PY'
import re,os,glob
def stat(f,tag):
    if not os.path.exists(f): return None
    rs=[];ws=[];wall=None;cfg=""
    for l in open(f,errors="ignore"):
        if l.startswith("CONFIG"): cfg=l.strip()
        m=re.search(r'RESULT reads=(\d+) read_hits=(\d+) writes=(\d+) wall=([\d.]+)s',l)
        if m: wall=float(m.group(4)); hits=int(m.group(2)); tot=int(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    if not rs: return None
    s=sorted(rs)
    return dict(tag=tag,n=len(rs),mr=sum(rs)/len(rs),p50=s[len(s)//2],
                mw=sum(ws)/len(ws),wall=wall,cfg=cfg)
print(f"{'system/arm':12s} {'win':>4s} {'meanR':>8s} {'p50R':>8s} {'meanW':>9s} {'wall':>8s}")
# axiom reference from the fsync sweep (shipped 5ms config)
ax=[]
for t in ("m5a","m5b"):
    f=f"bench/results/fs_{t}.log"
    if not os.path.exists(f): continue
    rs=[];ws=[];cd=None
    for l in open(f,errors="ignore"):
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    if rs:
        s=sorted(rs)
        ax.append((sum(rs)/len(rs), s[len(s)//2], sum(ws)/len(ws), cd, len(rs)))
if ax:
    m=lambda i: sum(a[i] for a in ax)/len(ax)
    print(f"{'AXIOM (5ms)':12s} {int(m(4)):4d} {m(0):8.0f} {m(1):8.0f} {m(2):9.0f} {m(3):8.1f}")
for t in ("r_matched","r_cache","r_nofsync","r_leveled"):
    r=stat(f"bench/results/r2_{t}.log",t)
    if not r: print(f"{t:12s} (missing/failed)"); continue
    print(f"{t:12s} {r['n']:4d} {r['mr']:8.0f} {r['p50']:8.0f} {r['mw']:9.0f} {str(r['wall']):>8s}")
    print(f"             {r['cfg']}")
PY
