#!/bin/bash
# Do FEWER flush threads reduce burst oversubscription and hand CPU back to readers?
#
# MEASURED BASIS. Readers lose 30% of each read to runqueue wait while system-wide CPU
# peaks at 81% and 1.5 cores sit idle. Not capacity, not placement -- BURSTINESS. Sampled
# system-wide runnable count at 2ms over 25s of churn:
#   1:14.2%  2:11.6%  3:8.3%  4-7:19.0%  8:3.1%  9-15:17.2%  >=16:26.5%
#   mean 8.18 runnable on 8 cores; >=8 runnable in 46.9% of samples.
# Half the time idle, a quarter of the time 2x oversubscribed.
#
# WHY FLUSH THREADS ARE THE FIRST TARGET: write bandwidth on this device is FLAT from 1
# to 8 threads (64KiB writes ~331 MB/s at 1/2/4/8 -- prior session finding). So 8 flush
# threads buy zero bandwidth while adding 8 threads to every burst. If burstiness is the
# cause, cutting them should lower reader runqueue wait and raise read throughput at no
# write cost. If write throughput drops, the flat-bandwidth finding does not hold at this
# operating point and that is worth knowing too.
set -u
cd /root/axiom-cpp
for ft in 8 4 2; do
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM ft$ft  flush-threads=$ft  $(date +%H:%M:%S)"
    AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads "$ft" --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/ft_${ft}.log" 2>&1
    echo "=== ARM ft$ft done $(date +%H:%M:%S)"
done
echo "=== FTSWEEP COMPLETE"
