#!/usr/bin/env bash
# THE DECIDING RUNS, EACH BRACKETED BY A DEVICE CALIBRATION.
#
# Two questions remain and both were previously unanswerable for the same reason
# -- everything was normalised against a stale frontier constant and compared
# across non-adjacent runs on a box that degrades monotonically:
#   Q1 which carry form ships?      inst T=150   vs  inst COMPENSATE
#   Q2 does it hold uninstrumented? noinst base  vs  noinst T=150
#
# bench/fiocal.sh runs before and after every arm, giving each arm:
#   - a CONTEMPORANEOUS Rmax/Wmax/K_frontier, measured minutes from its own
#     numbers rather than hours, so window K is comparable to what the device was
#     actually offering at that moment (the fixed 1.651 is known wrong -- a real
#     window measured 1.79, and you cannot exceed the frontier);
#   - a before/after DELTA, which is a direct measurement of how much the device
#     moved during that run. Drift stops being a confound to reason around and
#     becomes a number to subtract.
# Boundary calibrations are shared between neighbouring arms: 5 cals, 4 arms.
#
# Arms stay ADJACENT in the pairs that decide something (t150 next to comp,
# base next to t150) so the pairwise verdict survives even if a calibration
# turns out noisy.
#
# JUDGE ON: churn_wall + ops/s, window K vs that arm's own K_frontier, max tier
# occupancy (t0<=8, t1<=2), put-latency p99/p99.9, fgate (0 = the runs<=k
# enforcement never engaged), space amp + structure (no deferred debt), and both
# 20M sweeps + FORENSIC.
set -u
cd /root/axiom-cpp || exit 1
D=bench/results/bracket_driver.log

COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

run_cal() {   # $1 = tag
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  ./bench/fiocal.sh "$1" >> "$D" 2>&1
}

run_arm() {   # $1 = tag  $2 = binary  $3 = env assignment or empty  $4 = log
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== ARM $1 ($2, env='${3:-none}') -> $4" >> "$D"
  md5sum "$2" | awk -v t="$1" '{print "binary["t"]="substr($1,1,12)}' >> "$D"
  if [ -n "$3" ]; then env "$3" "$2" $COMMON > "$4" 2>&1; else "$2" $COMMON > "$4" 2>&1; fi
  echo "ARM $1 exit=$?" >> "$D"
}

run_cal cal0_pre_t150
run_arm inst_t150  ./build/axiom-cpp        AXIOM_PACE_MINSLEEP_US=150 bench/results/br_A_inst_t150.log
run_cal cal1_between_t150_comp
run_arm inst_comp  ./build/axiom-cpp        AXIOM_PACE_COMPENSATE=1    bench/results/br_B_inst_comp.log
run_cal cal2_between_comp_nibase
run_arm noinst_base ./build-noinst/axiom-cpp ""                        bench/results/br_C_noinst_base.log
run_cal cal3_between_nibase_nit150
run_arm noinst_t150 ./build-noinst/axiom-cpp AXIOM_PACE_MINSLEEP_US=150 bench/results/br_D_noinst_t150.log
run_cal cal4_post

echo BRACKETDONE >> "$D"
