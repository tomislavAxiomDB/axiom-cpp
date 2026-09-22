# V39: oversized-incoming rolling-bottom checkpoint

V39 is the next named implementation checkpoint after V38. It names the
pre-balancing rolling-bottom implementation with correct fresh-output fingerprint
K and bounded oversized-incoming absorption. It is not a storage-format version.
The 1x/2x/4x/8x memory multipliers are configurations of V39, not version numbers.

The last verified V38 checkpoint was cd659ae, followed by C11 CPU work, descriptor
and immutable scan metadata caching, scan-aware compaction, and rolling-bottom
experiments. This fork deliberately excludes the later cohort-rotation balancing
and rejected CPU/replay experiments. Main was left untouched.

When incoming data pages are at least four times a lone old bottom resident,
include that resident directly in the incoming merge. Preserve ordinary size-tiered
admission, exact-carry selection, the two-value bottom window, and existing memory
bounds. The policy is opt-in through AXIOM_ROLLING_OVERSIZED_FOLD=1; the sweep uses
it explicitly. Fresh output receives current fingerprint K. The exact durable
supersession marker makes ordinary and exact-carry absorption recoverable.

## Verified 2x point

Fresh 5B load + 1B A; 16/96 clients; WAL off; 64KiB micro-cache; both memtable and
pipeline budgets 2x. The control is the existing pre-balancing fresh-K run, not a
newly launched control. All 22 focused gates and end-to-end validation passed.

| Metric | Pre-balancing fresh-K control | V39, 2x |
|---|---:|---:|
| Load | 4.02544M/s | 4.10724M/s |
| Workload A | 1.68752M/s | 1.64993M/s |
| Load + A + cleanup | 1842.72630s | 1832.05117s |
| Negative-query FPR | 5.6711% | 3.5683% |
| Worst live fingerprint K, global K=37 | 34 | 37 |
| Routing bits/physical entry, excluding fences | 10.62593 | 10.54648 |
| Peak RSS / HWM | 8.17768GiB | 8.26667GiB |
| Whole-process device writes | 3340.898GiB | 3466.502GiB |

The small runtime difference is not a repeatable-speedup claim: timing already
differed before the policy fired, and a large penultimate merge overlapped A in
the candidate. This establishes improved fingerprint quality at roughly matched
runtime, not reduced write amplification (device writes rose 3.76%). Empty,
reusable run-ID registry slots are excluded from live-run K debt. All live runs
finished at effective fingerprint K=37, equal to global TRLMap K=37.

Exactly one fold combined 457,780,560 resident records with 2,458,491,968 incoming
records into one fresh 2,916,272,528-record bottom run. This is a verified boundary,
not a guarantee of zero K lag at every future size or value/update distribution.

Root-filesystem evidence:
/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9/FINAL-RESULTS.md
and its input, completed-result, and analysis manifests. Reproduction and focused
tests are in bench/checkpoints/20260922-oversized-incoming and tests/.
Tested executable SHA256:
3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.

The user requested fresh V39 1x, 4x, and 8x load+A measurements next. Those results
remain pending; reuse the completed 2x point to form the four-point comparison.
