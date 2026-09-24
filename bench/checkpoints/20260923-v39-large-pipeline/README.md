# V39 16x / 32x / 64x additional memory sweep

Status2026-09-23T02:03Z: user stopped the32x load after diagnosis of a fixed
512KiB parallel-flush workspace cutoff.16x completed;32x is a preserved partial
load;64x was never launched. Controller and child have exited, raw closed and
permissions restored. See ACTIVE-RUN.md for exact lifecycle and
FLUSH-SLOWDOWN.md for evidence and the proposed (not implemented) budget fix.

Authorized by the user on 2026-09-23. Serial order: 16x, 32x, 64x. Each arm is a
fresh 5B load followed by 1B workload A, 16/96 clients, WAL off, 64KiB micro-cache.
Both the per-shard memtable and total pipeline budget use the multiplier.

| Arm | Memtable bytes / shard | Pipeline bytes | Pipeline GiB |
|---|---:|---:|---:|
| 16x | 191,365,120 | 10,200,547,328 | 9.5 |
| 32x | 382,730,240 | 20,401,094,656 | 19 |
| 64x | 765,460,480 | 40,802,189,312 | 38 |

Question: does additional bounded memory improve completed load/A throughput,
or mainly increase RSS / shift work into cleanup? Report throughput, cleanup,
actual CPU/device work, HWM, routing BPE, measured FPR and live fingerprint K.
Compare with the existing completed 8x and the previous four-point table.
No new control, engine changes, harness changes, profilers or host tuning.

Reuse V39 e27b360 and binary SHA256
3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.
The previously validated controller/arm templates are mechanically specialized
only for the new multipliers, unit date and existing 8x baseline. The corrected
claim-retry checker is reused unchanged. No new commit is needed to run these
configurations; the new tooling is copied and checksummed in the root packet.

Preparation never opens or formats the DB. The existing guarded child replaces
only its exact completed predecessor's disposable raw scratch, preserving all
results/logs. The initial predecessor is the completed 8x b076c5df service.
Advance only after exact identity, native success, validation and hashes. No
implicit retries/resume and no stop authority carried from any earlier run.
All sources, binaries and logs are preserved on root. No restrictive RSS cap is
added; preparation requires at least 96GiB available RAM for ample headroom.
