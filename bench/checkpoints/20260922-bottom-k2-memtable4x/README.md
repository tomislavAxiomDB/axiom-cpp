# Rolling-bottom: both memtable and pipeline at 4x

Completed 08:15:40 UTC exit0/PASS. Result:
`/home/ubuntu/axiom-bottom-k2-memtable4x-A-5b.20260922.qface_sk`.
Full load **4.61338M/s**, full A **1.78334M/s**, cleanup **9.78964s**, RSS HWM
**9.40116GiB**. Relative to 8x/8x: -1.83% load, -4.37% A, -22.84% peak RSS.
Actual endpoint FPR differs (6.7276% vs 4.7296%); see FINAL-RESULTS.md and the
full comparison JSON in the result directory. Next user request is 2x/2x,
not another 4x run. The following records the completed experiment's plan.

User corrected the initial pipeline-only interpretation before any launch:
**both settings are 4x original**, not 8x memtables plus a 4x pipeline.
Memtable target 47,841,280 bytes/shard (45.625MiB), pipeline 2,550,136,832 bytes
(2432MiB). Rolling-bottom stays enabled; WAL off, 64KiB microcache, 16 load / 96
workload clients; fresh 5B load followed by 1B workload A. No engine change.

Use the already tested binary from the completed rolling 8x/8x result:
`/home/ubuntu/axiom-bottom-k2-memtable8x-A-5b.20260922.gonlbvju`.
Its 4.69960M/s load, 1.86484M/s A, 11.25760s cleanup and 12.18364GiB HWM form
the primary control. No new control is needed. The hypothesis is a lower-RSS
operating point; report any throughput/latency/I/O/FPR tradeoffs without assuming
a win, and include full cleanup and the unchanged memory-bound checks.

prepare.py copies the exact binary/source/30-gate packet and changes only both
memory settings plus run labels and exact validator expectations. Raw lifecycle
guards remain unchanged. All logs and checkpoints live on the root filesystem.
No stop request applies to this candidate; never inherit a historical stop.
After launch, monitor to full completion with 40-50s updates. See ACTIVE-RUN.md.
