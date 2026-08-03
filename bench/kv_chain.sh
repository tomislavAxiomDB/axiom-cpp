#!/bin/bash
set -u
cd /root/axiom-cpp
bash bench/gate.sh bench/results > bench/results/kv_gate.log 2>&1
echo "=== GATE DONE"
grep -iE 'missing|FAIL|FORENSIC|error|routing|bits' bench/results/gate_bitline.log 2>/dev/null | tail -12
grep -icE 'fail|error' bench/results/gate_torture.log 2>/dev/null
bash bench/cmprd_price.sh > bench/results/cp_driver.log 2>&1
echo "=== PRICE DONE"
tail -20 bench/results/cp_driver.log
