#!/usr/bin/env bash
# WHERE DOES CPU GO DURING CHURN, PER THREAD CLASS?
#
# The question this exists to settle: is the memtable-probe prefix the ~100us/Get
# that separates 92,715 Gets/s quiesced from 48,272/s under write load? memtable.h
# documents 1.47-2.03M shared lock acquisitions/s for 45-59k gets/s (~30 locks per
# Get), 1.2-4.6% blocking, and a profile putting 18.4% of CPU in locks and wakeups
# (pthread_rwlock_unlock 5.86%, try_to_wake_up 4.09%). If that is still true, the
# reader threads' time should land in pthread_rwlock_rdlock / futex / try_to_wake_up.
#
# --sort comm,sym, NOT a call graph: this binary has no frame pointers, so call-graph
# unwinding through libc is broken and produced contradictory attribution before.
# Threads are named (axiom-flush / axiom-cmpct / the reader pool), so comm separates
# the classes without needing stacks.
#
# Samples DURING CHURN ONLY -- waits for the post-load sweep to finish first, because
# ~43M of a run's Gets are verification-sweep reads on an idle device and profiling
# across them describes the wrong phase.
set -u
cd /root/axiom-cpp || exit 1
D=bench/results/perf_driver.log
while pgrep -x axiom-cpp >/dev/null; do sleep 5; done

AXIOM_PACE_COMPENSATE=1 ./build/axiom-cpp --test-churn --load 20000000 \
    --churn-ops 60000000 --fixed-keyspace --load-threads 8 --churn-threads 8 \
    --get-threads 8 --flush-threads 8 --compaction-threads 2 --fixed-run-size \
    --memtable-mb 32 > bench/results/perf_churn.log 2>&1 &
DBPID=$!
echo "db pid=$DBPID" >> "$D"

# Wait for churn to actually begin.
until grep -aq "POST-LOAD sweep: 20000000" bench/results/perf_churn.log 2>/dev/null; do
  sleep 3
  kill -0 $DBPID 2>/dev/null || { echo "db exited before churn" >> "$D"; exit 1; }
done
echo "churn started, sampling 30s" >> "$D"
perf record -F 499 -p $DBPID -o bench/results/perf_churn.data -- sleep 30 >> "$D" 2>&1
echo "perf record rc=$?" >> "$D"

{
  echo "===== BY THREAD CLASS ====="
  perf report -i bench/results/perf_churn.data --sort comm --stdio 2>/dev/null | head -25
  echo "===== BY comm,sym (top 40) ====="
  perf report -i bench/results/perf_churn.data --sort comm,sym --stdio 2>/dev/null | head -50
  echo "===== LOCK / WAKEUP SYMBOLS ====="
  perf report -i bench/results/perf_churn.data --sort sym --stdio 2>/dev/null \
    | grep -iE "rwlock|futex|wake|mutex|lock|sched" | head -20
} >> "$D" 2>&1
echo PERFDONE >> "$D"
wait $DBPID
echo "db exit=$?" >> "$D"
