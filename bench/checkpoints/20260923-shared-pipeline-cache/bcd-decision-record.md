# Authorized shared-cache B/C/D evaluation

The user explicitly requires measured B,C,D results, not projections or a
proposal for future work. Parent objective: finish all three candidate arms,
validate and report throughput/resources/cache behavior. A completed B alone
does not finish the task. Keep monitoring side questions and connection resets.

Reuse the exact completed A binary/configuration, including the current overly
reactive pressure policy. Do not mix a policy fix into this sweep. Each arm
freshly loads5B keys with16clients; B/D run1B operations, C500M,96clients.
WALoff,2.5% FPR target,1x memtables/608MiB pipeline,64KiB protected cache floor
plus borrowing, rolling bottom/oversized incoming folding, raw directNVMe2.
Existing completed controls only; document source/FPR/WAL comparability gaps.
Do not spend a new unchanged control. No commit/push requested.

Coordinator runs B -> C -> D as individually tracked services. Every child
must validate before its raw DB can be replaced by the next fresh load.
Check exact predecessor PIDs/start ticks/terminal status/hashes, raw serial,
no holders, exclusive benchmark lock and permission restoration as in A.
No automatic retry or stop request. A failure halts automatic sequencing for
inspection, not abandonment of the user objective. Only raw DB scratch is
discarded; all results/source/logs remain root-resident.

Report cumulative/recent throughput every40–50s while active. At completion,
validate full operation counts and no errors, joint cache+memtable bound and
terminal drain, floor, FPR/geometry, CPU/I/O, HWM and cleanup. Measure cache
loan duty/turnover/hits and memtable hits to answer why B/C/D differ from A.
Do not label this as a64KiB-only cache. Known A issue:250ms forecast shrinks
on lumpy retirements; mean loan47.5MiB/zero40%, only0.925% page-cache hits.
