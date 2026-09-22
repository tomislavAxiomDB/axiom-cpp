# Splinter 5B B--F, 96 workload clients, 2026-09-20

User authorized the remaining workloads after the successful 96-client A.
Run B, C, D, E, F serially, each on a fresh 5B-record database, with 96 workload
clients. B/D/F: 1B transactions each; C: 500M; E: 200M. F reports transactions,
not its approximately 1.5B database calls. A is not rerun: reuse the validated
838,335 txn/s result at
`/home/ubuntu/axiom-splinter-96-tight-5b.20260920.1gqnJn4A/runs/A`.

## Invariants and configuration

Keep the same qualified 128-slot executable/library and fixed memory settings:
6 GiB unified buffer pool, 1128 GiB arena, 192 MiB memtable, 4352 MiB checkpoint,
logging/direct I/O on, 4 KiB pages, 128 KiB extents, fanout 8, I/O depth 256,
26-bit filter hashes, scan prefetch off. Load 20 clients/32 normal/2 memtable
workers. Workload 96 clients/16 normal/2 memtable workers, except pure-read C
uses 4 normal workers. All splits fit 128 slots including coordinator reserves.
No engine, shared workload harness, host tuning or resource-cap changes.

Keys/values and mixes remain unchanged: hashed 8-byte binary keys, 120-byte
values, Zipfian except latest D, E scan lengths uniformly 1--100. The stock
load-to-run close/reopen is separately timed and included in total phase time.
The 6 GiB unified pool is not a 64 KiB microcache: compare with existing Axiom/
Rocks controls disclosing their 64 KiB data caches plus metadata, actual RSS,
and 20 versus 16 load clients. All workload client counts now match at 96.

Success of A at 6 GiB does not prove B--F will succeed or establish a global
memory minimum. Retain any failure, diagnose it, and do not silently increase
the cache, shrink counts, or score a partial run as complete.

## Lifecycle and persistence

Initial predecessor is the completed 96-client A above, not the cancelled
40-client B. No previous stop request carries into this queue. Before each raw
reuse, require the exact successful predecessor identity, exit 0, validation,
restored permissions, inactive service, absent process IDs, and verified inputs
and results. No cancellation exception is accepted. The B--F chain is fixed;
failed validation halts further launches without a retry or destructive cleanup.

Each child holds `/mnt/nvme1/.axiom-benchmark.lock`, verifies unmounted raw
`/dev/nvme2n1`, serial AWS648C7147E0B6DA632, no holders/open users/inflight I/O,
and root:disk 0660. Discard only its disposable 1128 GiB arena, rest 60 seconds,
and load from scratch. No interphase trim, prewrite or warmup. Restore ownership
on completion and ExecStopPost. Final F payload remains intact after completion.

Frozen engine, source archive, commands, exact process identities, logs, 250ms
CPU/I/O/RSS, 1s iostat, validated summaries and comparisons reside on root EBS.
Only synthetic database bytes/private correctness-test databases use local NVMe.
Detached controller advances and persists results across connection resets;
STOP_AFTER_CURRENT prevents new launches but never signals an active child.
An explicit stop requires the existing stop_tracked_ycsb_run.sh guard with the
new child's exact status/unit/PID/request UTC. No automatic restart or retry.

## Verification and launch

`python3 test_gates.py` validates all mixes, 96 clients, fixed counts/resource
settings, successful predecessor identities and ordered chaining. `bash -n
runner.sh` checks shell syntax. The shared telemetry sampler is unchanged.
Stage using `controller.py --prepare` into an empty root-filesystem mktemp
directory named `/home/ubuntu/axiom-splinter-96-bf-5b.20260920.XXXXXXXX`.
Run frozen `qualify.py`: correctness-only 1M load/100K B--F transactions at the
actual pool/arena/thread settings, holding the benchmark lock on private NVMe
files. These are not scored performance pilots. Then run `controller.py --check`
and launch the exact campaign.json controller unit with systemd-run --user.

Parent completion requires all five full-scale workloads, final cleanup and
validation, and comparisons to the existing controls. No new Axiom/Rocks control,
commit or push is authorized. Preserve unresolved issues and active identities
in CHECKPOINT.md and read live campaign-status.json before further action.
