# Compaction read-buffer fault churn

## Measured dependency

The 5B section-credit run is preserved at
`/mnt/nvme1/axiom-raw-nvme2-5b-A1b.section-credit.1uyeGVDt`.
At about 03:57:58 UTC it was explicitly converted to a diagnostic run.
Its full runtime is not an unperturbed performance score. Captures are in
`/mnt/nvme1/axiom-section-credit-diagnostic.grsIFoRr`.

The 30-second CPU/off-CPU captures straddle the end of bucket-49's large
fold (assembly ended 03:58:14.728; metadata/register publication ended
03:58:16.254) and subsequent work. They do not describe that entire fold.

* The sole `axiom-cmp-io` thread accumulated 3.863189 seconds off CPU in
  `io_uring_enter -> blkdev_direct_IO_async -> pin_user_pages_fast ->
  gup_fast_fallback -> __gup_longterm_locked -> down_read_killable ->
  rwsem_down_read_slowpath`. This is host memory-map-lock waiting during
  buffer pinning, not measured NVMe completion latency. It is an aggregate,
  not a claim of one uninterrupted 3.86-second stall.
* Pin/fault work accounts for approximately 2.380% of global sampled CPU
  cycle weight, versus 2.66% for that thread in total: approximately 89%
  of its own sampled CPU. Stacks include anonymous-page allocation.
* A separate 03:58:52 all-thread snapshot found five of eight merge
  producers waiting for read-pipeline submission capacity, seven of eight
  merge writers waiting on empty queues, and all 24 route workers idle.
  The read-service thread was inside SubmitKernel's io_uring syscall.
  This is a later merge, not bucket-49's route drain. Debugger suspension
  perturbed part of the surrounding low-bandwidth window.

The service both submits reads and harvests completions. Blocking it on
page faults or mmap_lock therefore withholds completed-read publication
and scheduler credits as well as new submissions:

```text
discard consumed read-buffer pages
             |
next direct read must fault / pin those pages again
             |
single submit + completion thread waits on mmap_lock
             |
completed reads / credits cannot be published; new reads cannot issue
             |
merge producers wait -> output queues drain -> disk has less useful work
```

Several allocation/retirement paths request the write side of mmap_lock.
Aggregated off-CPU stacks do not identify which writer held it during each
read-service wait. No unique holder, NAND cause, or fraction of the entire
5B run's underutilization is inferred from these samples.

## Change and invariants

Cooperative SortedRunReaders now write-touch each page of their existing
current and spare mappings once, on the range worker in Open. They reuse
those pages without MADV_DONTNEED on consumed prefixes/full chunks. Close
still drains the outstanding read before closing its descriptor and
unmapping both buffers. Legacy non-pipeline readers retain their previous
progressive discard behavior.

There is no extra buffer, cache, registration, request credit, worker,
retained pool, or additional data pass per refill. Both swapped buffers and
synchronous fallback use the same mappings. Explicit weighted chunk sizes
and ResidentBufferBytes admission are unchanged. Realized RSS can rise
versus early discard; the existing two-chunk reservation remains the ceiling.
TRLMap representation, steady memory, transient routing bounds, visibility,
WAL, metadata ordering, and recovery format are untouched.

Linux v7.0's [fast-GUP implementation](https://raw.githubusercontent.com/torvalds/linux/v7.0/mm/gup.c)
can pin present writable target pages without acquiring mmap_lock. Removing
the deliberate missing-page cycle targets the observed slow fallback. This
is not a guarantee against fallback after reclaim, COW, or page-table changes.

## Verification status

Ten focused correctness gates passed: sorted reader view/seek, asynchronous
read pipeline, compaction reader lifetime, database pool integration, bottom
epoch crash recovery, streaming route crash/finish recovery, database scan,
and small-cache scan. The new view tests cover exact 1/3/85/256-page mappings,
resident buffers throughout swaps/refills, no cooperative discards, legacy
discard behavior, failed spare allocation, and drain-before-unmap ordering.

The isolated causal probe uses the real CompactionReadPipeline with eight
producers, two 1 MiB buffers each, 512 identical reads per mode, and one
bounded mmap/touch/munmap pressure thread. Its own 8 MiB file was created on
the root filesystem in /var/tmp and immediately unlinked; no benchmark
device or database was accessed. /tmp is tmpfs on this host and would not
exercise this direct-I/O page-pinning mechanism.

The BPF-captured probe returned zero errors and zero outstanding requests in
both modes. For the identical 2,816 page-pin calls in each mode:

| Shared read-service metric | Discard on reuse | Prefault once, retain |
| --- | ---: | ---: |
| Slow GUP calls | 2,816 | 0 |
| mmap read-lock acquisitions inside GUP | 2,816 | 0 |
| Total pin-function elapsed time | 130.914 ms | 9.483 ms |
| mmap read-lock acquisition elapsed time | 1.648 ms | 0 |

Reuse startup was separately reported: 5.685 ms wall, 5.678 ms CPU, and
4,096 minor faults to populate the existing 16 MiB. It is not hidden free
work. Probe wall times were 3.148 s discard and 4.109 s reuse: this root-device
probe does NOT demonstrate a throughput improvement. It ran alongside short
correctness tests, uses different storage than the benchmark, and does not
reproduce the full load's lock contention. Its purpose and decisive result
are elimination of the deliberately repeated slow GUP path, not a speed score.
The full output is `read-buffer-reuse-causal.log` in the diagnostic directory;
the probe and trace are `bench/read_buffer_reuse_probe.cpp` and
`bench/read_buffer_reuse_gup.bt`.

No end-to-end gain is claimed yet. The unrelated, untested bounded memtable
retirement cleanup was removed from this candidate and preserved separately
in the section-credit queue's `bounded-memtable-retirement.patch`.

At the user's request, the diagnostic run was stopped using the identity-
and timestamp-checked guard: request 04:11:41 UTC, stopped 04:11:59 UTC.
The exact service was inactive with MainPID 0; runner 890646, YCSB 890739,
and wrapper 890736 were absent. Raw-device permissions were restored.
The last A heartbeat reported 878,744,067 operations, not a completed A result.
The load summary (5B / 1914.31 seconds) is retained as diagnostic context.
