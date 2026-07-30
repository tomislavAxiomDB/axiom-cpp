#!/usr/bin/env bash
# Route-loss hunt with the load phase BYTE-IDENTICAL to the reproducing runs
# (gb10/gb11/gb14): same --churn-ops 20000000, so the harness pre-generates the
# same 40M-key store and the load runs under the same memory pressure. The
# hunter exits right after the sweeps, so the churn phase never executes and
# cannot overwrite victims.
#
# Per attempt: load 20M -> quiesce -> in-memory route sweep -> 8-thread Get
# sweep -> per-victim route candidates + MAPSCAN home-slot dump -> exit.
# ~4.5 min/attempt. Incidence measured over gb9..gb15: 4 hits / 10 runs (40%).
set -u
cd /root/axiom-cpp || exit 1
N=${1:-10}
for i in $(seq 1 "$N"); do
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 --hunt-routes \
      > "bench/results/gb18_hunt3_${i}.log" 2>&1
  rc=$?
  r=$(grep -a "HUNT routes:" "bench/results/gb18_hunt3_${i}.log" | tail -1)
  g=$(grep -a "HUNT gets:" "bench/results/gb18_hunt3_${i}.log" | tail -1)
  echo "attempt $i rc=$rc |$r |$g"
  if [ "$rc" -eq 1 ]; then
    echo "=== HIT on attempt $i ==="
    grep -aE "ROUTELOSS|VICTIM" "bench/results/gb18_hunt3_${i}.log" | head -25
    break
  fi
done
echo "GB HUNT3 DONE"
