#!/bin/bash
# Where does the ~9us/Get of UNATTRIBUTED non-device time go? It is 68% of t_nondev and
# constant across every regime (8.9us at-rest, 9.2us post-load, 5.3us under churn), so it
# is the read path's remaining frontier. Two candidates with different signatures:
#   - ON-CPU work (page parse, zstd value decompress, find_candidate_page fence search) ->
#     perf sees it, and a segment timer would only confirm what perf already shows.
#   - BLOCKING (compacting_mutex_ at src/database.cpp:1989 is taken on EVERY Get and is the
#     one lock with no segment timer) -> perf CANNOT see it, and its absence from the
#     profile is itself the evidence.
# Profile the AT-REST sweep: quiesced, so readers dominate and nothing else muddies it.
set -u
cd /root/axiom-cpp
S=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
rm -rf build/test-data
AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 1 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 > bench/results/atperf.log 2>&1 &
DBPID=$!
echo "db pid $DBPID"
for i in $(seq 1 900); do
  grep -q 'at-rest-rd gets/s=' bench/results/atperf.log 2>/dev/null && break
  kill -0 $DBPID 2>/dev/null || { echo "db exited before at-rest phase"; exit 1; }
  sleep 1
done
sleep 5
echo "=== perf record on the AT-REST sweep, 25s $(date +%H:%M:%S)"
perf record -F 1999 -g --call-graph fp --pid $DBPID -o $S/atrest.data -- sleep 25 2>&1 | tail -1
echo "=== concurrent sweep lines (to confirm the regime while profiling):"
grep 'at-rest-rd' bench/results/atperf.log | tail -3
kill $DBPID 2>/dev/null; wait $DBPID 2>/dev/null
echo "=== per-comm CPU share:"
perf report -i $S/atrest.data --sort comm -g none --stdio --percent-limit 0 2>/dev/null | grep -E '^\s+[0-9]' | head -6
echo "=== axiom-get SELF time (percent of ALL samples):"
perf report -i $S/atrest.data --comms=axiom-get --no-children -g none --stdio --percent-limit 0.05 2>/dev/null | grep -E '^\s+[0-9]' | head -30
echo "=== ATREST PERF DONE"
