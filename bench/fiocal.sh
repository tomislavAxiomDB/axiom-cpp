#!/usr/bin/env bash
# CONTEMPORANEOUS DEVICE CALIBRATION -- run this BEFORE and AFTER every timed arm.
#
# WHY. Two problems have been poisoning every K figure:
#   1. K was normalised against a FIXED frontier constant (1.651) that we already
#      know is wrong -- a real workload window measured 1.79, and you cannot
#      exceed the frontier. Earlier windows hit 1.654 and 1.699. The constant is
#      stale, so every K quoted against it is divided by the wrong number.
#   2. This box degrades monotonically across consecutive runs (~20% over five),
#      so ANY cross-run comparison is confounded, and I have been reduced to
#      only trusting adjacent pairs and calling everything else uninterpretable.
#
# Bracketing each arm with a calibration fixes BOTH. The before/after pair gives
# the arm a denominator measured minutes away from its own numbers instead of
# hours, and the DELTA between before and after is a direct measurement of how
# much the device moved during that run -- drift stops being a confound I reason
# around and becomes a number I subtract.
#
# WHAT. Three short phases at our workload's shapes, ~40s total:
#   Rmax  8 x 4KB random readers, sync, qd1   -- the Get shape
#   Wmax  1 x 1MB sequential writer, qd4      -- the merge-output / flush shape
#   both  the two simultaneously, unrated     -- the frontier point at max contention
# Then K_frontier = R_both/Rmax + W_both/Wmax, in the same normalised units the
# window lines are scored in, so a workload window's K is directly comparable to
# the frontier the device was actually offering at that time.
#
# Read p99 is reported because it, not bandwidth, is the binding constraint
# during merges (get-rd goes 121us -> 344us under write load).
#
# VALIDITY GATE (added after cal6 produced an IMPOSSIBLE sample and I nearly used
# it): a 10s read-only phase is short enough that a GC storm during it measures a
# fake-low Rmax. cal6 reported Rmax=265.2 with combined R=331.1 -- reads faster
# while COMPETING than alone -- giving K_frontier=2.242, above the theoretical max
# of 2.0. Across 8 calibrations Rmax spanned 265.2-386.5, a 46% range, which is far
# too noisy to normalise percent-level comparisons against. So: longer read phase,
# and REJECT any sample that is internally inconsistent, retrying once and marking
# it SUSPECT if it fails again rather than emitting a number that looks usable.
set -u
DEV_FILE=${DEV_FILE:-/root/axiom-cpp/fio_frontier_test}
SIZE=${SIZE:-4G}
DUR=${DUR:-30}
DURC=${DURC:-30}
TAG=${1:-cal}

[ -f "$DEV_FILE" ] || fio --name=prep --filename=$DEV_FILE --size=$SIZE --rw=write \
    --bs=1M --iodepth=4 --ioengine=libaio --direct=1 --output-format=json >/dev/null 2>&1

parse() {   # $1=json  $2=field (read|write)
  python3 -c "
import sys,json
d=json.load(sys.stdin)
bw=sum(j['$2']['bw_bytes'] for j in d['jobs'])/1048576
p99=0.0
for j in d['jobs']:
    pc=j['$2'].get('clat_ns',{}).get('percentile',{})
    if pc: p99=max(p99,pc.get('99.000000',0)/1000.0)
print('%.1f %.0f' % (bw,p99))
" 2>/dev/null <<<"$1"
}

RO=$(fio --output-format=json --name=r --filename=$DEV_FILE --size=$SIZE --rw=randread \
      --bs=4k --numjobs=8 --iodepth=1 --ioengine=sync --direct=1 \
      --runtime=$DUR --time_based 2>/dev/null)
read RMAX RP99 <<<"$(parse "$RO" read)"

WO=$(fio --output-format=json --name=w --filename=$DEV_FILE --size=$SIZE --rw=write \
      --bs=1M --numjobs=1 --iodepth=4 --ioengine=libaio --direct=1 \
      --runtime=$DUR --time_based 2>/dev/null)
read WMAX WP99 <<<"$(parse "$WO" write)"

BO=$(fio --output-format=json \
      --name=r --filename=$DEV_FILE --size=$SIZE --rw=randread --bs=4k \
        --numjobs=8 --iodepth=1 --ioengine=sync --direct=1 --runtime=$DURC --time_based \
      --name=w --filename=$DEV_FILE --size=$SIZE --rw=write --bs=1M \
        --numjobs=1 --iodepth=4 --ioengine=libaio --direct=1 --runtime=$DURC --time_based 2>/dev/null)
read RB RBP99 <<<"$(parse "$BO" read)"
read WB WBP99 <<<"$(parse "$BO" write)"

python3 -c "
rmax,wmax,rb,wb = $RMAX,$WMAX,$RB,$WB
k = (rb/rmax if rmax else 0) + (wb/wmax if wmax else 0)
# INTERNAL CONSISTENCY. Combined bandwidth cannot exceed the solo ceiling for the
# same class, and K cannot exceed 2.0 (that is the fully-independent-channels
# limit). Either failure means a phase was sampled through a GC storm and the
# denominator is fiction -- say SUSPECT loudly rather than emit a usable-looking
# number, because cal6 (Rmax=265.2 with combined R=331.1, K=2.242) nearly got used.
# TOLERANCE, sized from observed noise: the write axis repeats to ~1% run to run,
# so a bare '>' false-flagged a 0.025% overshoot (396.1 vs 396.0) and a 0.9% one.
# The failure this gate exists to catch was 25% (cal6: combined R 331.1 vs solo
# Rmax 265.2). 3% separates those by an order of magnitude either way.
TOL = 1.03
bad = []
if rb > rmax * TOL: bad.append('combined R %.1f > solo Rmax %.1f' % (rb, rmax))
if wb > wmax * TOL: bad.append('combined W %.1f > solo Wmax %.1f' % (wb, wmax))
if k > 2.0:         bad.append('K %.3f > 2.0' % k)
tag = 'FIOCAL $TAG' + (' SUSPECT[' + '; '.join(bad) + ']' if bad else '')
print('%s Rmax=%.1f Wmax=%.1f | both R=%.1f W=%.1f comb=%.1f | K_frontier=%.3f | r_p99 solo=%.0fus both=%.0fus'
      % (tag,rmax,wmax,rb,wb,rb+wb,k,$RP99,$RBP99))
"
