# Space management for idle-cache campaign

No benchmark results, tables, logs or implementation archives were deleted.

The inactive DB fixtures /tmp/axiom-bottom-epoch-crash-{1135931,1135563,555714,
894477,1133655} were moved to /mnt/nvme1/axiom-retired-test-dbs.OOGokLg4/ after
verifying their PIDs were absent and no open files. This recovered RAM/tmpfs,
NOT root space; /tmp is a separate mount. They remain recoverable until stop.

Root space: the inactive 2026-08-25 capture
/home/ubuntu/axiom-cpp/bench/results/serious-profile-e4a2e10-20260825/B-100m/AXIOM-B/perf-load-fold.data
is preserved beside its original path as perf-load-fold.data.gz. The original
uncompressed bytes (1,294,160,648) and gzip-decompressed stream both hash to
59a99cb99a067d7f9d04182080f5dcd94b4a0be58f98d933fdcef93fb40a2029.
The compressed root copy is ~77MiB. Restore with gzip -dk when needed; no
profiling samples were dropped. An additional raw copy is temporarily retained
at /mnt/nvme1/axiom-perf-lossless-archive.XASrKt0z/perf-load-fold.data, but root
contains the complete lossless capture and does not depend on that NVMe copy.
