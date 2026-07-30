#!/usr/bin/env bash
# IS THE PACING SLEEP'S GRANULARITY THE BINDING LIMIT ON ADMISSION?
#
# Measured (scratchpad/sleepgran.cpp, 2000 samples/point, this box): sleep_for
# adds a roughly CONSTANT ~54us however little is asked for --
#   2.86us -> 56.10us (19.61x) | 30us -> 83.50us | 100us -> 154.02us | 300us -> 354.90us
#
# A 96-byte churn put (key_len=24, valueLenDist(16,128)) owes 2.86us at the
# 32 MB/s floor, so sleeping per put loses C/(cost+C) = 54/(2.86+54) = 95% of
# the intended rate and pins admission near num_writers/C = 8/54us -- observed
# in-run at w/s=224,208 (21.5 MB/s) with bp=7.53 of 8 writers blocked and ALL
# TIERS EMPTY, below the floor's own 349,525 puts/s cap, which pacing alone
# cannot produce.
#
# ARM B carries sub-granularity debt on write_pace_ns_ instead of sleeping it.
# The fetch_add already accumulates the deficit, so a put that skips its sleep
# leaves the clock further ahead and a later put pays the arrears in one
# correctly-sized sleep: identical long-run rate, only the quantisation changes.
#
# ONE BINARY, arms differ only by env, back to back, no ABBA.
#
# JUDGE ON, together:
#   churn_wall / ops/s        -- the effect
#   max tier occupancy        -- t0<=8, t1<=2, or the "win" is deferred debt
#   put-latency p99.9/p99.99  -- arm B may sleep ~554us where A slept ~56us
#   fgate                     -- 0 means the runs<=k enforcement never engaged;
#                                non-zero means admission overshot and the
#                                invariant caught it (that is the telltale)
#   both 20M sweeps + FORENSIC -- correctness is not negotiable
set -u
cd /root/axiom-cpp || exit 1

COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

for arm in A B; do
  case $arm in
    A) US=0   ; L=bench/results/minsleep_A_sleepevery.log ;;
    B) US=500 ; L=bench/results/minsleep_B_carry500us.log ;;
  esac
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== arm $arm: AXIOM_PACE_MINSLEEP_US=$US -> $L ===" >> bench/results/minsleep_driver.log
  AXIOM_PACE_MINSLEEP_US=$US ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "arm $arm (minsleep=${US}us) exit=$?" >> bench/results/minsleep_driver.log
done
echo ALLDONE >> bench/results/minsleep_driver.log
