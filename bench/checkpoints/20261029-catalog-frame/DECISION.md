# Remove the catalog body-to-header completion dependency

Parent objective remains open: remove measured serialization/repeated work and
improve representative relational performance without changing the validated
resource profile or TRLMap synchronization. No more control runs. The completed
readable-memory candidate is the next comparison baseline: load525.660606s,
51,147.3199 measured commits/s, full lifecycle PASS23:16:19UTC.

Evidence: the corrected WAL-owner capture in
`/mnt/ebs-archive/axiom-relational-metadata-view.20261029/passive-waits`
attributed21.98% of sampled sync-worker blocked time to catalog-body I/O and
22.27% to header I/O. These are sampled thread waits, not whole-engine elapsed
time or a predicted speedup. Source confirms that `Volume::Sync` waits for the
body write to return before encoding and issuing its adjacent header.

Current chain: capture exact inode revisions -> data durability barrier ->
allocate/clear/copy body -> submit and wait for body -> encode header -> submit
and wait for header -> catalog durability barrier -> advance durable revisions,
epoch/sequence and retirement. This all occupies the existing commit serializer.

Required ordering: all captured valid pages must be durable before publishing a
recoverable catalog; acknowledgement and extent reuse require a complete durable
frame. Recovery validates header checksum, payload checksum, epoch and consecutive
sequence together. It does not require the header and body to reach storage in a
particular order. An incomplete new checkpoint must leave the old bank usable.

Replacement: prepare one aligned frame containing the same header and padded
payload, before the data barrier. Clear only the header/padding, copy the payload
once and encode fixed header fields without a growing temporary vector. Submit
the entire adjacent frame through one ExactIO call. Keep both durability barriers,
commit serialization, revision capture/recheck, bank rotation and retirement.
The aligned allocation remains4096+round(payload), exactly the prior header and
body allocation total. No added queue, worker, cache, capacity or format version.

This removes one required I/O completion-to-submission round trip and the CPU
preparation gap between those writes. It does not claim new overlap between WAL
groups, remove the global catalog serializer or eliminate client wakeups. A short
write still requires ExactIO to retry the remainder; failure cannot advance the
acknowledged revision or reclaim captured tombstones.

Tests must observe the real physical submission, not only a helper's byte image.
Hold its completion and prove an independent data write still finishes while
catalog revision/retirement remain pending. Check exactly one complete-frame
submission in the ordinary path, partial-write/EINTR continuation, failure and
retry, header-only/body-only/corrupted-frame crash recovery, acknowledged-frame
survival, and checkpoint bank rotation. Existing pool/WAL/transaction durability
and recovery gates remain required. Then run the unchanged full representative
lifecycle against the completed baseline; do not substitute a microbenchmark or
another control. Continue the parent work if acceptance fails.

Qualification completed 2026-10-29T23:43:30.039257+00:00: focused storage-pool test plus40 relevant release tests,8 ASan/UBSan tests and4 exact performance-binary relational variants all PASS. Receipt `qualification-status.json`, unit `axiom-relational-catalog-frame-qualify-20261029-r1.service`, invocation `007d760cdad94ddc9aba746f7c2da964`, controller989000/ticks372704712. All gates passed on the first frozen candidate; no runtime edits or reruns. Existing SQL/legacy operation parity is reused from readable-memory because operation code and workload are unchanged; native exact-binary and full representative validation are required anew. Deterministic submission tests establish the dependency and durability properties, not a speedup.
