# Missing-Get slice: decision and unfinished implementation

Status: implementation and offline guards ready for guarded submission; NOT
compiled or natively qualified. `missing-launch.json`, if present, is the actual
submitted root/unit identity; its status file controls execution. Existing worker/
cache/variable/scan-frontier packets are frozen and untouched. This slice follows them; it does
not replace a running or queued study. Parent authorization includes0/10/50%
missing Gets and a separate negative-query evaluation of routing/filter behavior.

Question: at the same actual memory and arrival model, how do useful hit/miss
queries, their latency, physical reads, CPU and rejection change as missing-query
share rises? Distinguish whole-engine absent Gets from Axiom's existing settled
TRLMap-only FPR probe. That probe never establishes end-to-end missing-Get speed.

Keep fresh5B stored records and their8-byte keys/constant120-byte fields unchanged.
For an intentionally absent query, append one fixed byte to the normal8-byte
query key: nine bytes cannot equal any stored8-byte key. The resulting query
stays in the existing scattered key range, rather than an always-outside-min/max
range. Positive and negative requests use the same Zipfian rank selection;
independent request-ID-derived choice selects0/10/50% negatives.100% is supported
only as a useful directed qualification option unless separately added to trials.

This is an explicit **query-width difference** (hits8bytes, negatives9bytes), not
a pure same-width missing-fraction ablation. Report it and per-class supplied key
bytes. All engines receive identical bytes. A larger logical ID passed through
the legacy FNV encoder was rejected as the guarantee: this study has not proved
that encoder is a permutation over disjoint ID domains. No extra pre-read,
probabilistic membership oracle, negative-result cache or changed load encoding.

Initial scope read-only C only, fixed value lengths; reject missing flags in mixed
or variable profiles until their combined semantics are separately qualified.
Retain original0% controls with driver/query-width caveats, no gratuitous rerun.
Use the existing96-worker low-memory settings and C offered-rate prefix; unsaturated
points yield lower bounds, not invented capacity. Native engine code stays fixed.

Required implementation/gates before any run:

- Immutable expected-miss flag in request metadata, independent of queue rejection
  and worker count; preserve0% streams and queue slot size.
- Separate positive READ and expected READ_MISS offered/accepted/rejected/completed
  ledgers, native-call and response/queue/execution histograms. Only actual
  `kNotFound` on a designated negative query is a successful missing-key outcome.
- Positive-queryNotFound, negative-queryOK, I/O/decode errors or other statuses
  fail the trial; do not simply permit all READ_FAILED samples. Native adapter
  not-found counters must exactly reconcile with confirmed missing outcomes.
- Return zero values for successful misses; count9supplied key bytes instead of8.
  Keep every rejected arrival and its class in overload accounting. Failed engine
  calls must never be reclassified as useful work.
- Directed malformed config/status, replay, overload, late-drain, byte/latency
  conservation tests; native content/present/absent checks on each binding;
  generator headroom and small native qualification. Build only when idle.
- Full fresh5B10%/50% trials on all3engines only after those gates, then report
  observed fractions, per-class work, resources and all lifecycle costs.

Implementation: the optional expected-miss flag fits existing queue-slot padding
(compile-time test required). `DBWrapper` resolves an optional read-outcome
measurement interface once at construction; the original Measurements vtable and
all native adapter/library objects stay intact. All common-driver objects must be
rebuilt. Both outer result verification and inner native-call status must agree.
Per-class histograms are allocated only when the study is enabled, and their
memory is included in process HWM. New version3 status bookkeeping is a harness
change relative to existing0% controls; do not attribute small differences solely
to missing fraction or pretend it is a byte-identical driver ablation.

Three offline validator/native-error mutation tests, four source/runner/dependency
tests and six existing offered-tool tests passed. C++ namespace/slot-size/TLS,
fake-driver replay/wrong-outcome/overload/drain and compatibility tests are written
but NOT compiled/run. Native tests verify exact present/absent content, unchanged
scan population and clean reopen, followed by10M offered10/50/100% checks on each
engine. The100% case is qualification only. Generator headroom is tested at1.2M
arrivals/s for0/10/50/100% before native measurements. Any failure halts the queue
without stopping a benchmark or automatically skipping/retrying the gate.

`missing_campaign.py --launch` submits a detached successor waiting on exact
scan-frontier rootwycutoc4. Only after all nine predecessor arms pass does it build,
qualify and run six fresh5B curves:10%/50% × AxiomON/Rocks/Splinter, original cache
budgets,96service/16load, six180s Csteps100/200/350/500/650/800k/s. Stored records
remain identical. Reuse the0% controls; report observed missing fractions and
separate class rejection/latency. Rates below saturation are lower bounds.

The broader same-width/key-shape, production-derived, scan-sensitivity, aging,
correctness and repetition work remains open. Submission is not completion.
No current stop, commit or push requested.
