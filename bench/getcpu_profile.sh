#!/bin/bash
# WHY: the entire remaining read-path win is the 15.9us/Get of NON-DEVICE time that holds
# cmp-idle depth at 6.44 of 8 (arithmetic closes to two digits against measured qd6.4).
# During deep merges depth is already 8.0/8, so no software lever exists there.
# So: profile ON-CPU time of the axiom-get threads on the NOINST binary and find out
# where those microseconds actually are, instead of guessing which ones to chase.
set -u
cd /root/axiom-cpp
S=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
rm -rf build-noinst/test-data
AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 --skip-verify > bench/results/getcpu_run.log 2>&1 &
DBPID=$!
echo "db pid $DBPID"
# wait for the churn phase to actually start (load must finish first)
for i in $(seq 1 400); do
  grep -qE 'CHURN|churn' bench/results/getcpu_run.log 2>/dev/null && break
  kill -0 $DBPID 2>/dev/null || { echo "db exited early"; exit 1; }
  sleep 1
done
sleep 8   # let churn reach steady state
echo "=== perf record on axiom-get threads, 25s  $(date +%H:%M:%S)"
perf record -F 999 -g --call-graph fp --pid $DBPID -o $S/get.data -- sleep 25 2>&1 | tail -3
echo "=== record done, db still running: $(kill -0 $DBPID 2>/dev/null && echo yes || echo no)"
wait $DBPID
echo "=== RUN COMPLETE"
echo "=== FLAT SELF-TIME, axiom-get threads only:"
perf report -i $S/get.data --comms=axiom-get --no-children -g none --stdio --percent-limit 0.4 2>/dev/null | head -50
echo "=== CALLERS, axiom-get threads only:"
perf report -i $S/get.data --comms=axiom-get --children -g graph,0.5,caller --stdio --percent-limit 1.5 2>/dev/null | head -90
