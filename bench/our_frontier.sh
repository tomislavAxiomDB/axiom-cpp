#!/bin/bash
# OUR read/write frontier, traced with OUR OWN write path instead of fio.
#
# WHY NOT fio. Every objection to the earlier fio mixed arm was about SHAPE: it wrote one
# clean rate-limited 64K sequential stream with no fsync barriers, while axiom writes a WAL
# with 200 fsync/s, flush output, and compaction output, and burns memtable CPU on the same
# cores as the readers. Matching that shape synthetically means defending a model. Pacing
# our OWN writers with --write-rate-mb (src/main.cpp:3921, pacer at :5197) makes the shape
# correct by construction -- real WAL, real fsyncs, real flush, real memtable cost, real CPU
# contention -- and the curve it traces is the one that actually governs us.
#
# WHAT THIS ANSWERS. Reads are ~89-92% of the device ceiling when QUIESCED (measured: the
# read path is clean), but only ~55-63% in compaction-idle windows. Compaction-idle is NOT
# quiesced -- the write path is at full rate there. So the chronic loss is caused by WRITES,
# not by compaction reads, and this sweep prices it: reads/s as a function of write rate,
# from near-idle to unlimited.
#
# METHOD NOTES
#  - Churn op count SCALES WITH THE RATE so every arm churns for ~the same wall time. A
#    fixed op count would make the slow arms run 10x longer and hand them a completely
#    different amount of accumulated GC debt and merge activity.
#  - Rates INTERLEAVED round-robin, never ramped: a monotonic ramp correlates accumulated
#    device debt with the independent variable and manufactures a slope.
#  - The unlimited arm is the control and appears in every round.
#  - Report the read distribution, not just the mean. Reads are bimodal (merge-active vs
#    not) and a blended mean hides which mode moved. Do NOT bucket windows by r/s itself --
#    bucketing on the outcome variable moved windows between groups and compared different
#    populations once already.
set -u
cd /root/axiom-cpp
ROUNDS=${ROUNDS:-2}
CHURN_S=${CHURN_S:-60}
# MB/s of logical bytes. Records average 96B, so 67 MB/s ~ 700k puts/s ~ the unpaced rate.
RATES=${RATES:-"8 16 32 64 0"}     # 0 = unpaced control
# READER THREADS. Measured 2026-08-02: the device knee needs ~16 outstanding requests, and
# 8 synchronous readers each spending ~27us off-device per Get sustain only qd 6.77 -- half
# the knee. 24 threads sustain qd 20.31 and reach 89% of the 400 MiB/s read ceiling in
# compaction-idle windows (94.7% of the 100,016 iops ceiling). Per-read CPU is IDENTICAL at
# both counts (27.3us), so the extra threads are not less efficient, there are just enough
# of them to fill the device. The original curve was taken at 8 and understates us badly.
GET_THREADS=${GET_THREADS:-24}
TAG=${TAG:-ourfront24}

arm() {
  local round=$1 rate=$2
  local ops
  if [ "$rate" = "0" ]; then ops=45000000
  else ops=$(python3 -c "print(int($rate*1e6/96*$CHURN_S))"); fi
  rm -rf build/churn-data
  local tag="wr${rate}_r${round}"
  echo "=== ARM $tag rate=${rate}MB/s churn_ops=${ops} $(date +%H:%M:%S)"
  ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops "$ops" \
    --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads "$GET_THREADS" \
    --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
    --write-rate-mb "$rate" --report-every-s 1 --skip-verify \
    > "bench/results/${TAG}_${tag}.log" 2>&1
  echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}

for r in $(seq 1 $ROUNDS); do
  for w in $RATES; do arm "$r" "$w"; done
done

python3 - <<'PY'
import glob, re, os, statistics as st
rows = {}
for p in sorted(glob.glob('/root/axiom-cpp/bench/results/ourfront24_wr*_r*.log')):
    m = re.search(r'ourfront_wr(\d+)_r(\d+)\.log', os.path.basename(p))
    rate = m.group(1)
    w = re.findall(r'\[([0-9.]+) s\] w/s=(\d+) r/s=(\d+)', open(p, errors='replace').read())
    if not w: continue
    ws = [int(x[1]) for x in w]; rs = [int(x[2]) for x in w]
    rows.setdefault(rate, []).append((st.mean(ws), st.mean(rs), rs))
if not rows: raise SystemExit('no arms parsed')
print("--- OUR FRONTIER (per-arm values, then medians across rounds)")
print(f"{'rate MB/s':>10} {'n':>3} {'w/s':>10} {'r/s mean':>10} {'r/s p25':>9} {'r/s p50':>9} {'r/s p90':>9}")
for rate in sorted(rows, key=lambda x: (float(x) == 0, float(x))):
    arms = rows[rate]
    allr = sorted([v for _, _, rs in arms for v in rs])
    q = lambda f: allr[int(f * (len(allr) - 1))]
    print(f"{(rate if rate!='0' else 'unpaced'):>10} {len(arms):>3} "
          f"{st.median([a[0] for a in arms]):>10,.0f} {st.median([a[1] for a in arms]):>10,.0f} "
          f"{q(.25):>9,} {q(.50):>9,} {q(.90):>9,}")
# Exchange rate between adjacent paced points: reads gained per MB/s of writes given up.
ks = [k for k in sorted(rows, key=lambda x: float(x)) if k != '0']
print("--- EXCHANGE RATE (reads/s gained per MB/s of write rate given up)")
for a, b in zip(ks, ks[1:]):
    ra = st.median([x[1] for x in rows[a]]); rb = st.median([x[1] for x in rows[b]])
    wa, wb = float(a), float(b)
    print(f"  {b:>3} -> {a:>3} MB/s : {(ra-rb)/(wb-wa):8.1f} reads/s per MB/s")
PY
echo "=== OUR FRONTIER DONE"
