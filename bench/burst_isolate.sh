#!/bin/bash
# Does reducing thread count cut reader runqueue wait, AT EQUAL WRITE RATE?
#
# THE TRAP THIS AVOIDS. Three separate experiments tonight were ruined by an unpinned
# writer: fewer WAL fsyncs, and fewer flush threads, both made writes FASTER, which raised
# CPU load and made reads WORSE -- so the read effect of the change was unmeasurable.
#   ft8: get-rd 204.0  rdrq 38.5us/get  w/s 1,054,329  cores 5.54
#   ft4: get-rd 180.4  rdrq 53.3us/get  w/s 1,333,959  cores 6.14   <- +27% w/s, not comparable
# When the workload is "churn as fast as possible," any efficiency gain converts into
# extra write throughput and regenerates the pressure being removed. So pin the writer.
#
# --write-rate-mb is TOTAL MB/s of nominal 96B KVs, split across churn threads, paced
# against a CUMULATIVE schedule (so it self-corrects for the ~53us sleep_for granularity
# rather than losing rate to it). 80 MB/s ~= 833k puts/s, achievable in every arm.
#
# ESTABLISHED CAUSE OF THE WAIT: burstiness, not capacity or placement. System-wide
# runnable count sampled at 2ms over 25s of churn: 1:14.2% 2:11.6% 3:8.3% 4-7:19.0%
# 8:3.1% 9-15:17.2% >=16:26.5%, mean 8.18 on 8 cores. Half the time idle, a quarter of
# the time 2x oversubscribed. Ruled out: cgroup quota, cpuset, steal (0.02%), IRQ
# funnelling (8 queues 1 IRQ/CPU), IO scheduler (identical kyber/none/mq-deadline),
# kernel threads (NOT-OURS 0.0-0.2 cores), device (gt32 hits 89.4% of read ceiling).
#
# HYPOTHESIS: at fixed write rate, fewer threads = smaller bursts = less reader
# runqueue wait = more read throughput. If rdrq does NOT fall, thread count is not the
# burst driver and the burstiness is intrinsic to the pipeline's wake pattern.
set -u
cd /root/axiom-cpp
for ft in 8 4 2; do
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM p$ft  flush-threads=$ft write-rate-mb=80  $(date +%H:%M:%S)"
    AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 30000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads "$ft" --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --write-rate-mb 80 --report-every-s 1 --skip-verify > "bench/results/pin_${ft}.log" 2>&1
    echo "=== ARM p$ft done $(date +%H:%M:%S)"
done
echo "=== PINSWEEP COMPLETE"
