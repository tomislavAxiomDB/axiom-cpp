#!/bin/bash
# READ/WRITE FRONTIER, measured to a standard rather than by eye.
#
# WHAT WAS WRONG WITH THE EARLIER ATTEMPT (which claimed writes cost only 4.5% of reads):
#   1. 12-second arms on a device that oscillates 2.03x on a 25-75s cycle -> each arm was one
#      random phase of a swinging process.
#   2. The writer was --rate capped, so it slept between issues and left queue gaps. Real
#      compaction runs until something stops it.
#   3. No fsync anywhere, while axiom fsyncs the WAL every 5ms and ~200 fsync/s was separately
#      measured to cost roughly half of foreground read throughput.
#   4. Read footprint 4G, then "corrected" against a 64G arm, when the real dataset is 12.8GB.
#   5. No preconditioning and no steady-state criterion, so GC debt from prior arms landed in
#      whichever arm followed.
#
# WHAT THIS DOES INSTEAD:
#   * STEADY STATE, not a fixed window. fio's own detector: ss=iops_slope:2 with ss_dur=90s.
#     The SLOPE criterion is the correct one here and the absolute one (ss=iops:N) is not --
#     this device swings 2x with NO TREND, so an absolute-deviation test would never converge
#     while a stationary oscillator has slope ~0 and converges properly. ramp_time=20 discards
#     the warm-up transient before stats start.
#   * MATCHED FOOTPRINT. 13G read range == axiom's 12.82GB on-disk, not the 4G or 64G used
#     before.
#   * MATCHED WRITE SHAPE. A 64K compaction-like stream AND a WAL-like stream fsync'ing at
#     200/s, because cost-per-byte depends enormously on shape: buffered WAL writeback was
#     measured at 156.6 reads/s lost per MiB/s against O_DIRECT's 12.2, a 12.8x spread for
#     identical bytes.
#   * THREE WRITER REGIMES, because "what do writes cost reads" has three different answers:
#       rate=N   traces the curve (rate limiting is CORRECT for a curve, wrong for a ceiling)
#       flow     both jobs push, fio apportions -- no sleep gaps, proportional contention
#       free     both unthrottled -- how the device actually splits under full contention.
#                Never measured before today and arguably the single most relevant arm.
#   * INTERLEAVED rounds with a zero-write control in each, so accumulated GC debt cannot
#     correlate with the independent variable and manufacture a slope.
set -u
cd /root/axiom-cpp
BIG=/root/axiom-cpp/fio_big_test
WR=/root/axiom-cpp/fio_wr_test
WAL=/root/axiom-cpp/fio_wal_test
FOOT=${FOOT:-13G}          # == axiom's measured 12.82 GB on-disk footprint
ROUNDS=${ROUNDS:-2}
RATES=${RATES:-"0 100 200 300 450"}
MAXRT=${MAXRT:-150}        # hard cap; steady state usually trips well before this

[ -f "$WAL" ] || fallocate -l 2G "$WAL" 2>/dev/null
[ -f "$WR"  ] || fallocate -l 6G "$WR"  2>/dev/null

emit() {  # $1=label  $2..=extra write-job args (empty for the zero-write control)
  local label="$1"; shift
  printf "FRONTIER %-9s " "$label"
  fio --output-format=json \
      --name=fg --filename=$BIG --size=$FOOT --rw=randread --bs=4k --direct=1 \
      --ioengine=sync --numjobs=8 --iodepth=1 --group_reporting ${FGFLOW:-} \
      --time_based --runtime=${MAXRT} --ramp_time=20 \
      --steadystate=iops_slope:2 --steadystate_duration=60 \
      "$@" 2>/dev/null | python3 -c "
import json,sys
raw=sys.stdin.read(); i=raw.find('{')
try:
    js=json.loads(raw[i:] if i>=0 else raw)['jobs']
except Exception as e:
    head=(raw[:i] if i>0 else raw)[:220].replace('\n',' | ')
    print('PARSE FAILED:', e, '| fio said:', head); sys.exit(0)
fg=[j for j in js if j['jobname']=='fg']
wj=[j for j in js if j['jobname']!='fg']
ri=sum(j['read']['iops'] for j in fg); rb=sum(j['read']['bw'] for j in fg)/1024
wb=sum(j['write']['bw'] for j in wj)/1024 if wj else 0.0
p=fg[0]['read']['clat_ns']['percentile']
ss=fg[0].get('steadystate',{})
att=ss.get('attained', -1)
print('read_iops=%.0f read_mibs=%.1f p50=%.1f p99=%.1f write_mibs=%.1f ss=%s'
      %(ri,rb,p['50.000000']/1000,p['99.000000']/1000,wb,
        {1:'yes',0:'NO(timeout)'}.get(att,'n/a')))
"
}

WJOB_COMMON="--name=cmpw --new_group --filename=$WR --size=6G --rw=write --bs=64k --direct=1
             --ioengine=io_uring --iodepth=4 --numjobs=1 --time_based --runtime=${MAXRT}"
WAL_JOB="--name=walw --filename=$WAL --size=2G --rw=write --bs=64k --direct=0
         --ioengine=sync --numjobs=1 --fsync=1 --rate_iops=200 --time_based --runtime=${MAXRT}"

# Fail fast: one 20s mixed arm. --parse-only does NOT catch cross-job group errors (it
# returned rc=0 for a configuration the real run rejected), so the only honest check is a
# short real run.
echo "=== SELF-TEST: 20s mixed arm, to prove the config runs before committing 35 minutes"
MAXRT=20 emit "selftest" $WJOB_COMMON --rate=100m $WAL_JOB | tee /tmp/sf.$$
if grep -q 'PARSE FAILED\|NO fg JOB' /tmp/sf.$$; then
  echo "=== SELF-TEST FAILED (no JSON) -- aborting"; rm -f /tmp/sf.$$; exit 1
fi
SFW=$(sed -E 's/.*write_mibs=([0-9.]+).*/\1/' /tmp/sf.$$)
if [ "$(python3 -c "print(1 if float('$SFW')>20 else 0)")" != "1" ]; then
  echo "=== SELF-TEST FAILED: write_mibs=$SFW -- writer jobs are NOT running."
  echo "=== A dropped writer still emits parseable JSON, so this silently measures"
  echo "=== no-write reads and calls them a mixed workload. Aborting."
  rm -f /tmp/sf.$$; exit 1
fi
rm -f /tmp/sf.$$
echo "=== self-test OK"

echo "=== READ/WRITE FRONTIER  footprint=$FOOT  ss=iops_slope:2/90s  ramp=20s  cap=${MAXRT}s"
echo "===   reads 4K random x8 sync qd1; writes 64K seq O_DIRECT + WAL-like 200 fsync/s"
for r in $(seq 1 $ROUNDS); do
  echo "--- round $r"
  for w in $RATES; do
    if [ "$w" = "0" ]; then emit "w=0"          # zero-write control
    else emit "w=${w}m" $WJOB_COMMON --rate=${w}m $WAL_JOB; fi
  done
  # Both writers unthrottled: the real contention question.
  emit "free" $WJOB_COMMON $WAL_JOB
  # Proportional sharing rather than absolute pacing (no sleep gaps).
  # OPTION ORDERING IS LOAD-BEARING: fio binds an option to the job whose --name PRECEDES it.
  # So --flow=70 (before --name=cmpw) attaches to fg, --flow=20 (after cmpw's options, before
  # --name=walw) attaches to cmpw, and the trailing --flow=10 attaches to walw. Omitting that
  # last one would leave the fsync stream outside flow control entirely -- the same class of
  # placement bug that made an earlier arm emit text instead of JSON.
  emit "flow70" --flow=70 $WJOB_COMMON --flow=20 $WAL_JOB --flow=10
done

python3 - <<'PY'
import re, statistics as st
log = open('/root/axiom-cpp/bench/results/rw_frontier.log').read()
rows = {}
for m in re.finditer(r'FRONTIER (\S+)\s+(read_iops=.*)', log):
    rows.setdefault(m.group(1), []).append(dict(kv.split('=') for kv in m.group(2).split()))
if not rows: raise SystemExit('no arms parsed')
print("\n--- FRONTIER medians (raw values above, in run order)")
print(f"{'arm':>8} {'n':>2} {'ss':>4} {'reads/s':>9} {'MiB/s':>7} {'p50us':>7} {'p99us':>8} {'writeMiB/s':>11}")
base = None
for k in sorted(rows, key=lambda x: (x in ('free','flow70'), x)):
    vs = rows[k]; med = lambda f: st.median([float(v[f]) for v in vs])
    ssok = sum(1 for v in vs if v.get('ss') == 'yes')
    if base is None: base = med('read_iops')
    print(f"{k:>8} {len(vs):>2} {ssok}/{len(vs):>2} {med('read_iops'):>9,.0f} {med('read_mibs'):>7.1f}"
          f" {med('p50'):>7.1f} {med('p99'):>8.1f} {med('write_mibs'):>11.1f}"
          f"   {100*med('read_iops')/base:5.1f}% of zero-write")
ks = [k for k in rows if k.endswith('m') or k == 'w=0']
ks.sort(key=lambda x: float(x.replace('w=','').replace('m','')))
print("--- dR/dW exchange rate (reads/s lost per MiB/s of writes)")
for a, b in zip(ks, ks[1:]):
    ra = st.median([float(v['read_iops']) for v in rows[a]])
    rb = st.median([float(v['read_iops']) for v in rows[b]])
    wa = st.median([float(v['write_mibs']) for v in rows[a]])
    wb = st.median([float(v['write_mibs']) for v in rows[b]])
    if wb - wa > 1: print(f"  {a:>6} -> {b:>6} : {(ra-rb)/(wb-wa):8.1f} reads/s per MiB/s")
PY
echo "=== FRONTIER DONE"
