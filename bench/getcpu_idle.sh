#!/bin/bash
# WHY: the previous profile was merge-weighted (readers blocked, 0.40 cores) and told us
# little about the regime that matters. The +29% headroom is in CMP-IDLE windows, where
# depth is 6.4 of 8 and the whole shortfall is 15.9us/Get of non-device time whose largest
# component (unatt=7.6us) is UNATTRIBUTED by our own instrumentation.
# So: trigger perf ONLY when r/s shows a cmp-idle window, on the noinst binary.
# r/s is a benchmark counter so it still reports without instrumentation (io[] does not).
set -u
cd /root/axiom-cpp
S=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
rm -rf build-noinst/test-data
AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 --skip-verify > bench/results/gci_run.log 2>&1 &
DBPID=$!
echo "db pid $DBPID"
N=0
for i in $(seq 1 300); do
  kill -0 $DBPID 2>/dev/null || break
  RS=$(grep -oE 'r/s=[0-9]+' bench/results/gci_run.log 2>/dev/null | tail -1 | cut -d= -f2)
  [ -z "${RS:-}" ] && { sleep 1; continue; }
  if [ "$RS" -gt 55000 ]; then
    N=$((N+1))
    echo "burst $N at r/s=$RS  $(date +%H:%M:%S)"
    perf record -F 1999 -g --call-graph fp --pid $DBPID -o $S/idle$N.data -- sleep 4 2>&1 | tail -1
    [ $N -ge 4 ] && break
  fi
  sleep 1
done
echo "=== bursts captured: $N"
kill $DBPID 2>/dev/null; wait $DBPID 2>/dev/null
for f in $(seq 1 $N); do
  echo "=== BURST $f : per-comm"
  perf report -i $S/idle$f.data --sort comm -g none --stdio --percent-limit 0 2>/dev/null | grep -E '^\s+[0-9]' | head -6
  echo "=== BURST $f : axiom-get self-time"
  perf report -i $S/idle$f.data --comms=axiom-get --no-children -g none --stdio --percent-limit 0.02 2>/dev/null | grep -E '^\s+[0-9]' | head -28
done
echo "=== IDLE PROFILE COMPLETE"
