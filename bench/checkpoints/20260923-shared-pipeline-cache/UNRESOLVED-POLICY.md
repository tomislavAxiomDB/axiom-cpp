# Shared cache: two measured policy restrictions, not fixed in B/C/D

Update2026-09-23: user subsequently authorized both fixes. Implemented,
qualified and measured: all fresh5B A/B/C/D arms completed/PASS. C reached607MiB
borrowing and+12.3% throughput; mixed-workload rates changed only modestly, with
CPU/latency caveats retained. See IDLE-RESULTS.md and IDLE-ACTIVE.md. E/F were
subsequently requested and are active; see EF-ACTIVE.md. The text below preserves
the original diagnosis and campaign boundary, not the current implementation.

The active B/C/D campaign deliberately uses the same qualified binary as A.
User was told the forecast-shedding fix is absent, replied "Sounds good", and
subsequently identified C's106MiB borrowing as a serious future fix. No stop
request was made. Finish C500M and D1B; do not silently change the campaign.

## 1. Forecast-driven shrink without new reservation demand

PipelineCachePolicy observes250ms allocation/retirement deltas and reserves
one second of positive net growth, in addition to already-hard-reserved active
generations. Lumpy retirement timing can shrink cache even though that growth
fits existing promises. Exact writer admission already reclaims cache before
granting an otherwise unchanged generation. A mean loan47.5MiB/zero40% and
0.925% SST-page hit rate demonstrate this restriction's measured behavior;
they do not establish a corrected policy's attainable throughput.

Next implementation must distinguish actual additional reservation demand from
growth already covered by a live reservation. Preserve hard combined bounds,
floor, synchronous reclaim before grant, and no budget-lock-held callbacks.

## 2. Idle prepared successor owns a full future-write promise

At2026-09-23T13:24--13:25Z, C has no writes and no immutable/flushing memtables:

- active_memtable_total239,201,104B (~228.1MiB);
- active_memtable_budgeted249,024,112B (~237.5MiB, includes reserved workspace);
- immutable_memtable_total0, pooled_memtable_total0;
- memtable_reserved_now510,132,224B =486.5MiB, two live reservations;
- cache_pipeline_reserved_now111,390,720B =106.230469MiB; writer reclaims0;
- pipeline637,534,208B =608MiB.

Database::AcquirePreparedMemtableSet rearms preparation after every activation.
MemtablePrepareThreadMain keeps a prebuilt successor until it is consumed,
replaced, or shutdown. AllocateMemtableSet reserves a whole growth envelope
before constructing it. The second full reservation therefore persists during
read-only C; there is no idle-release or shrink-to-actual-allocation path.

The cache policy lends only608 -486.5MiB, less minimum_set/8 headroom (~15MiB),
and rounds to charged slabs:106.230469MiB. This is a reservation limit, NOT
observed write pressure. Roughly243MiB is held for the next generation's future
growth. Its actual constructed memory must remain charged if retained; do not
simply relabel all reserved bytes as free while leaving allocation unaccounted.

Future remedy: make unused prepared-generation growth reservations reclaimable
under low write pressure, while retaining/accounting useful prepared structure
where appropriate and reacquiring capacity before further allocation/activation.
Active dirty data is real storage; lending its bytes additionally requires safe
flush/retirement or a representation change, not an accounting-only adjustment.

User clarified the intended no-write regime: essentially the whole608MiB pipeline
should become cache capacity, not merely its currently unreserved remainder.
Agreed: a sustained read-only transition must safely drain remaining dirty data,
release active/successor growth reservations and idle write headroom, then lend
the budget (including cache metadata). Returning writes reclaim BEFORE actual
allocation. The separately funded64KiB obligatory floor stays protected. This
clarification is not permission to terminate or silently change the active sweep.

Required focused checks: idle read-only reclaim; returning writers during cache
copies/reclaim; preparer/rotation lock ordering; no overcommit; no hard-grant or
load-overlap regression; obligatory floor; failure/drain/shutdown behavior.
Do not implement against one function without reading the full budget/token,
preparer/activation/rotation, allocator and ownership/recovery/test paths.

Evidence: campaign/runs/C/memory-samples.tsv, run.log; src/database_cache.cpp;
include/pipeline_cache_policy.h; src/database.cpp AllocateMemtableSet,
AcquirePreparedMemtableSet, MemtablePrepareThreadMain; include/memtable_budget.h.
