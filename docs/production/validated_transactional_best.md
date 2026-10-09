# Validated transactional best: 47,144.641597 commits/s

The frozen implementation in `axiom-relational-write-contention.20261009.000018`
is the best completed Axiom total-throughput result in this comparison. It is
9.745% below the retained batched Rocks result of 52,234.724766 commits/s.
The parent throughput and latency work remains active.

The run used 999,561,142 seed keys, 96 transaction callers, 16 loaders,
600 seconds of recorded warmup and 1800 seconds of measurement, with the
approved production profiles. Ordinary pressure waits occur before batch/shard
ownership; fitting batches prepare under shared admission. Exact-key ownership
stages allocation and reclamation outside the common registry lock. Routing
recovery accepts valid stable-bottom bindings with zero encoded value bits.
The retained batched point-read procedure is common to both adapters.

Measured all-attempt mean latency in milliseconds: NewOrder 1.977160,
Payment 1.324519, OrderStatus 2.095375, Delivery 3.457560, StockLevel 8.563926.
Mixed CPU averaged 24.619997 cores, peak RSS was 4.846840 GiB, Close took
1.093243 seconds, and reopen took 58.174200 seconds. NewOrder and Payment
means remain above Rocks; some other means and tails regressed against the
preceding Axiom implementation. This is a measured best total-throughput
checkpoint, not completion of the optimization objective.

Validation: 33 core checks, actual disabled-uring snapshot and transaction
models, four finite async-pwrite EIO, both relational models/history/reopen,
legacy/unequal/96-caller bounded fixtures, production preflight, exact updated
and reopened counters, 10,000 sampled relations, frozen source/binary/library
verification and drained process/observer checks. The source tree committed
here matches all 399 qualified source hashes in the frozen run. Later rejected
candidates and in-progress fixes remain outside this commit.

See `bench/workloads/results/20261009-transaction-write-contention.md` and
`docs/production/transaction-write-contention-decision.md`. The complete packet
is `/mnt/nvme1/axiom-relational-write-contention.20261009.000018`; its immutable
root archive and receipt are under
`/home/ubuntu/axiom-evidence/20261008-model-costs/completed-write-contention*`.
Reproduction uses the committed production/mixed profiles and the frozen
packet's `experiment.json`, `launch-command.json` and qualification scripts.
Do not format the retained raw pool or change its configuration.
