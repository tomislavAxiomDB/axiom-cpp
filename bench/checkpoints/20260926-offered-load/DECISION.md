# Common offered-load evaluation — active implementation

Parent Stage3 authorized by comprehensive evaluation plan. Bounded-tail candidate
is complete; see ../20260925-f-and-transitions/idle-tail-results.md. No benchmark
is currently running. Do not mistake the new measurement path for engine tuning.

Question: at the same independent arrival rate, where do per-class response-time
tails and overload begin for Axiom, Rocks and Splinter? Existing synchronous
closed-loop clients cannot answer this because stalls reduce offered arrivals.
Reference: https://www.usenix.org/conference/nsdi-06/open-versus-closed-cautionary-tale

Implement one common opt-in scheduling path; preserve existing closed-loop runs.
Absolute monotonic arrival times, reproducible seed/identities, independently
scheduled producer, bounded queue, explicit rejection accounting. Never wait for
queue capacity or a DB call in the producer. Keep arrival-to-completion latency,
producer lateness, queue waiting and execution/engine-call latency separate.
Do not omit rejected/late work or reset a phase while prior requests remain live.
Drain accepted work and include cleanup after all scheduled arrivals are counted.

Start with Poisson arrivals; periodic mode is an explicitly labeled diagnostic.
Request replay must not depend on service completion, worker assignment, or
rejection. Native content/count/memory tests and no-op/synthetic-service load
qualification must establish that the generator is not the measured ceiling.
If generator lateness is substantial, report/invalidate the claimed offered-rate
point rather than shifting arrival clocks to the current time.

Initial common fixed-record C and mixed profile. For replayable mixed inserts,
lookups/overwrites/scans target the initially loaded domain; new unique inserts
use deterministic identities and may be rejected without creating unresolved
acknowledgment holes. This is an explicit variation of the earlier growing-domain
mixed test, not an identical replay of its engine-dependent visible frontier.
Keep record encoding/fields/length/scan semantics common to all adapters. No
atomic-RMW advantage: client Read then Update remains one logical transaction.

Next: finish shared driver integration/metrics and directed tests; freeze/build
all native bindings and qualify before 5B. Reuse the tuned cache/direct-I/O/WAL
contracts. Do not launch another control merely to replace already valid evidence.
No engine default-policy change, commit or push requested.

## Generator qualification and first grid

Completed synthetic diagnostics (not database performance): old mutex/wakeup
path missed800k/s; sequence ring alone and removing a shared occupancy RMW did
not solve it. Targeted800k perf capture xqg6JEm2 recorded36,727 samples, zero
reported loss. Producer spent over half its samples in kernel wake/scheduling;
workers also contended in kernel spin locks. Batched notification counted all
published requests, including already-consumed ones. Limit wake count to queue
work still unclaimed. This preserves immediate admission, bounded storage,
consumer work conservation and close/drain; no deliberate batching delay.
After correction800k/s p99producer6us,response10us,4,000,734 completed/0rejected;
1.2M/s p99producer22us,response26us,5,999,398 completed/0rejected. 1.6M/s remained
generator-limited (p99producer598,015us), explicitly not qualified.
New full frozen build repeated1.2M: p99producer97us, directed/batched concurrency,
mixed replay/overload/late-drain/error gates and original phase-driver gates PASS.
Root /home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/build.

Initial exploratory grid: C100/200/350/500/650/800k offered/s; mixed
100/200/300/400/500/650k. Six180s increasing-rate phases per fresh5B database,
Poisson seed2026092601,16load/96service workers, queue65,536 requests, initial
loaded key domain, standard Zipfian request selection. Same requests across
engines, unique inserts use N+arrivalID. No implication of production-derived mix.
Each curve is one continuous increasing-load trial: earlier backlog/topology
carries forward; report full phases and interval series, not independent steady
state points. C then mixed for Axiom sharingON (default drain), Rocks64KiB,
Splinter6GiB; all WALoff/direct-I/O using previously tuned native settings.
No bounded-tail default promotion. Per-point generator p99lag above100us is
flagged as unqualified, not an engine latency claim or an application SLO.
Include rejected arrivals, accepted late completions, tail drain, all CPU/memory,
and useful rows/bytes. Repetitions/concurrency sweeps remain subsequent work.

Storage: two inspected byte-identical dependency packfiles in inactive August
builds deduplicated through hard links, both root paths/content retained with
verified SHA256s; redundant raw copies onNVMe are not required for durability.
Receipt /home/ubuntu/axiom-offered-dedup.20260926.2sPMpadG, root free
1,626,398,720bytes afterward. No source/results/logs removed. Native qualification
PASS all three engines, same replay hash; content/reopen plus10M offered schedule.
Evidence /home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/native-qualification.
