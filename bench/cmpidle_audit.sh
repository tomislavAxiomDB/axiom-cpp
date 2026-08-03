#!/bin/bash
# WHY ARE CMP-IDLE READS ONLY 184.9 MiB/s WHEN 8 MB/s-PACED READS REACH 324 MiB/s?
#
# Both are "compaction not reading". The difference must scale with WRITE RATE. Four
# candidates, and this run separates them PER WINDOW rather than over a whole run:
#   H1 UNACCOUNTED READS -- device reads exceed get-rd + cmp-rd. Checked whole-run before
#      (app 319.5 vs diskstats 317.9, matched) but NEVER inside cmp-idle windows alone.
#   H2 WRITE INTERFERENCE -- compaction/flush WRITES continue while compaction reads pause.
#   H3 CPU STARVATION -- readers held ~0.94 cores with 0.87 thread-equivalents on the
#      runqueue; a reader that cannot get scheduled cannot keep a request in flight.
#   H4 FSYNC BARRIERS -- WAL at 200/s.
#
# Runs the INSTRUMENTED build on purpose: this is an ACCOUNTING question, not a throughput
# one, so the instrumented build's slower absolute numbers do not matter -- only whether
# the bytes add up. Ship/no-ship still comes from noinst.
#
# Windows are classified by cmp-rd (the treatment), NEVER by r/s (the outcome) -- bucketing
# on the outcome variable moved windows between groups and compared different populations
# once already this project.
set -u
cd /root/axiom-cpp
BIN=build/axiom-cpp
[ -x "$BIN" ] || { echo "no instrumented build at $BIN"; exit 1; }
rm -rf build/churn-data

# /proc/diskstats sampler: field 6 = sectors read, field 10 = sectors written (512B each).
( prev_r=0; prev_w=0
  while :; do
    read -r _ _ _ _ _ sr _ _ _ sw _ < <(grep ' vda ' /proc/diskstats)
    if [ "$prev_r" -ne 0 ]; then
      echo "DISKSTAT rd_mibs=$(( (sr-prev_r)/2048 )) wr_mibs=$(( (sw-prev_w)/2048 ))"
    fi
    prev_r=$sr; prev_w=$sw; sleep 1
  done ) > bench/results/cmpidle_diskstat.log 2>/dev/null &
SAMPLER=$!
trap "kill $SAMPLER 2>/dev/null" EXIT

echo "=== instrumented 100M churn, per-window io accounting $(date +%H:%M:%S)"
$BIN --test-churn --load 100000000 --churn-ops 100000000 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 --skip-verify > bench/results/cmpidle_audit.log 2>&1
echo "=== run rc=$? $(date +%H:%M:%S)"
kill $SAMPLER 2>/dev/null

python3 - <<'PY'
import re
t = open('/root/axiom-cpp/bench/results/cmpidle_audit.log', errors='replace').read()
rows = []
for ln in t.splitlines():
    if 'w/s=' not in ln or 'bg[' not in ln: continue
    g = lambda k, d=0.0: (lambda m: float(m.group(1)) if m else d)(re.search(k, ln))
    rows.append(dict(
        w=g(r'w/s=(\d+)'), r=g(r'r/s=(\d+)'),
        cmprd=g(r'cmp-rd\s+([0-9.]+)'), getrd=g(r'get-rd\s+([0-9.]+)'),
        cmpwr=g(r'cmp-wr\s+([0-9.]+)'), fluwr=g(r'flu-wr\s+([0-9.]+)'),
        walwr=g(r'wal-wr\s+([0-9.]+)'),
        getcpu=g(r'axiom-get:n\d+/cpu([0-9.]+)'), getrq=g(r'axiom-get:n\d+/cpu[0-9.]+/rq([0-9.]+)'),
        cores=g(r'cores=([0-9.]+)')))
if not rows:
    raise SystemExit('no instrumented windows parsed -- does this build emit bg[] fields?')
idle = [x for x in rows if x['cmprd'] < 5.0]      # classified by the TREATMENT
busy = [x for x in rows if x['cmprd'] >= 5.0]
def show(name, s):
    if not s: print(f'{name}: none'); return
    n = len(s); avg = lambda k: sum(x[k] for x in s)/n
    print(f'{name}  n={n}')
    print(f'   reads {avg("r"):9,.0f}/s   get-rd {avg("getrd"):7.1f}  cmp-rd {avg("cmprd"):7.1f} MiB/s')
    print(f'   writes: cmp-wr {avg("cmpwr"):7.1f}  flu-wr {avg("fluwr"):6.1f}  wal-wr {avg("walwr"):6.1f} MiB/s')
    print(f'   reader cpu {avg("getcpu"):.2f} cores, runqueue {avg("getrq"):.2f} thread-equiv; total {avg("cores"):.2f} cores')
    print(f'   IMPLIED read amp: get-rd/(reads*4KiB) = {avg("getrd")/max(avg("r")*4/1024,1e-9):.2f}')
show('CMP-IDLE (cmp-rd < 5 MiB/s)', idle)
show('CMP-BUSY', busy)
PY
echo "=== CMPIDLE AUDIT DONE"
