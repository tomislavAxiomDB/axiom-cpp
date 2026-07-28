#!/bin/bash
# CPU HUNT. The device is now known not to be the constraint: D5 measured 48-52%
# utilisation and queue depth ~4 of nr_requests=256 in EVERY compaction-thread arm,
# with writes at 196-237 MB/s against a ~400 MB/s cap. So whatever limits the churn
# phase to ~510k ops/s is upstream of the disk.
#
# Profiles the CHURN PHASE ONLY, at the new auto compaction default. Load and drain
# have completely different profiles -- the drain has no writers at all -- and folding
# them together is what produced misleading attributions before.
#
# perf notes for this box: there is NO virtualised PMU, so hardware events fail with
# "PMU Hardware doesn't support sampling" -- use cpu-clock. And -k CLOCK_REALTIME is
# incompatible with tracepoints, so leave the clock alone.
#
# Also records cores-busy from /proc/PID/stat over the same window: an on-CPU profile
# tells you where the cycles GO, not whether cycles are the constraint. If cores-busy
# is well under 8, the bottleneck is neither disk nor CPU but serialisation, and the
# next step is off-CPU (sched:sched_switch ranked by blocked DURATION, then filtered
# to the critical path) rather than this profile.
set -u
SP=/root/axiom-cpp/bench/results
mkdir -p "$SP"
LOG=$SP/cpuhunt2.log
PERF=$SP/cpuhunt2.perf
SECS=${SECS:-60}
cd /root/axiom-cpp || exit 1

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
./build/axiom-cpp --test-churn --load 50000000 --churn-ops 150000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 --compaction-threads 2 --fixed-run-size --memtable-mb 32 --skip-verify > "$LOG" 2>&1 &
PID=$!
echo "db pid=$PID; waiting for churn phase"
while ! grep -q "post-load drain quiesced" "$LOG" 2>/dev/null; do
  kill -0 $PID 2>/dev/null || { echo "FAILED: db exited before churn"; tail -5 "$LOG"; exit 1; }
  sleep 2
done
sleep 15   # past the initial burst, into steady state
echo "attaching perf for ${SECS}s"

U0=$(awk '{print $14+$15}' /proc/$PID/stat); T0=$(date +%s.%N)
perf record -F 199 -e cpu-clock -g -p $PID -o "$PERF" -- sleep "$SECS" 2>&1 | tail -2
U1=$(awk '{print $14+$15}' /proc/$PID/stat); T1=$(date +%s.%N)
awk -v u=$((U1-U0)) -v a=$T0 -v b=$T1 'BEGIN{d=b-a; c=(u/100)/d;
  printf "\nCORES BUSY during profile: %.2f of 8 (%.0f%% of the machine)\n", c, 100*c/8 }'

kill $PID 2>/dev/null; wait $PID 2>/dev/null
echo "=== on-CPU profile (self time, >=0.7%) ==="
perf report -i "$PERF" --stdio --no-children -g none --percent-limit 0.7 2>/dev/null | head -45
