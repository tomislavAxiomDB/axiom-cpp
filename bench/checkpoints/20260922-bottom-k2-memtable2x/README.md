# Rolling-bottom: both memory settings at 2x

**COMPLETED 2026-09-22 08:53:03 UTC**, exit0 / validation PASS. Results:
4.14743M/s load, 1.69128M/s A, 8.23384s cleanup, 8.24330GiB RSS HWM.
Full four-setting comparison and preserved diagnostics are in
`/home/ubuntu/axiom-bottom-k2-memtable2x-A-5b.20260922.iklidnrm/FINAL-RESULTS.md`.
Actual final FPR differs across settings (2x 9.4415% due to older deepest
witnesses); do not present this as an equal-measured-FPR memory frontier.
The requested experiment is complete. No queued follow-on; do not relaunch.

User requested this point after completed 1x, 8x and 4x runs. Fresh 5B load +
1B A; rolling-bottom enabled, WAL off, 64KiB microcache, 16/96 clients.
Memtable target **23,920,640 bytes/shard** (22.8125MiB); pipeline
**1,275,068,416 bytes** (1216MiB). Both exactly 2x original, half of 4x.
Same frozen tested binary; no engine, fingerprint-policy or shared-harness edits.

Primary control / exact raw predecessor:
`/home/ubuntu/axiom-bottom-k2-memtable4x-A-5b.20260922.qface_sk`, completed
08:15:40 UTC, exit0/PASS. Load 4.61338M/s, A 1.78334M/s, cleanup 9.78964s,
RSS HWM 9.40116GiB. FPR endpoint 6.7276%, not equal to 8x's 4.7296%; existing
regeneration debt changes with topology/timing. Preserve actual FPR reporting.

Prepare with prepare.py, which reuses the prior frozen runner and changes only
both memory args, labels and exact validator expectations. Configuration gate
test rejects wrong 1x/4x/8x values, wrong mode/cache/WAL. Existing 30 passing
engine gates are reused for the identical binary, not represented as new tests.
Do not relaunch or overwrite an already-used result directory.

Root had insufficient spare space for another independent executable copy.
dedup_frozen_binary.py verified both completed 8x and 4x packets, binary SHA,
metadata and process inactivity, then atomically replaced the duplicate 4x
binary with a hardlink to the identical 8x executable. Both paths/bytes and
all checksums remain unchanged; 46,940,160 allocated bytes reclaimed. The new
2x packet also hardlinks this immutable executable. Do not modify any frozen
binary path in place. No logs/results were deleted, no disk-space gate weakened,
and all artifacts remain on root (not ephemeral NVMe).

See ACTIVE-RUN.md for exact launch identity. Monitor through full load/A and
cleanup, 40-50s updates. Compare full throughput, latency, HWM, CPU/device I/O,
routing BPE, actual FPR and memory bounds; preserve gains and losses honestly.
