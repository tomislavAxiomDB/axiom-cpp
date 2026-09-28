# Equal-mean variable-record stage: implementation decision

Parent authorized this study; execute after the queued cache frontier, not
concurrently. This is a synthetic isolation experiment, not MixGraph or a trace.
State09:36Z: implementation and guarded successor packet ready for submission;
no new common driver compiled or variable native trial run yet. Launch receipt
variable-launch.json is authoritative once present; ACTIVE.md tracks its service.
Generator, supplied-byte ledgers, length-sensitive hashes, private-client size
histograms and per-size native-call latency implemented.5offline runner/build/
packet tests,3byte/size mutation tests and6existing offered tests PASS. C++
model/telemetry/replay/overload gates are written but uncompiled; native content,
growth/shrink, scan and six clean reopens are written but unrun. All these gates
must pass after the cache frontier ends before the first new5B arm. No current
worker/cache packet, binary or setting changed. Constant bytes and hash retained
by design; compiled tests bind the old3000-request hash15237096986441394943.

Question: do size variability and size-changing overwrites alter useful work,
CPU, read/write amplification, space, memory or tails at the SAME expected
logical byte population? Keep the8-byte keys and one field namedfield0.
The serialized row overhead is14bytes; mean full KV therefore142bytes as before.

Initial models all have expected120-byte field values:

| Model | Value lengths | Probability |
|---|---|---|
| Existing constant |120|1|
| Bounded uniform |integers16..224|1/209 each|
| Bounded discrete long-tail |40,72,136,264,520,1032|32,16,8,4,2,2 out of64|

The last row is an explicitly designed truncated, shifted powers-of-two
distribution, not a fitted production law. Exact weighted mean7680/64=120.
Finite sampled means and full length histograms must be reported, not assumed.
Why cap here: inspected Splinter btree.h defines inline message threshold as
35% of a4KiB page (~1433bytes);1032+14 stays below it. A1536-byte initial tail
would instead exercise its blob representation. Cross-threshold values belong
in a separate, clearly named larger-record sensitivity test, not a hidden change
in this first variance study. Qualification must verify actual native limits.

Length and contents must depend on seed plus loaded-key/request identity, not
worker scheduling, rejection or shared mutable generator state. Use a separate
length PRNG domain so key/op/arrival streams stay unchanged. New inserts use
unique request-derived identities. Updates independently choose new lengths,
exercising growth and shrinkage without an added engine read. A client RMW still
uses exactly one Read plus one Update and counts as one transaction.

Retain constant mode byte-for-byte, including existing request-stream hashes.
New variable mode must record its model, bounds, value-length-sensitive stream
hash, observed per-size counts/latencies and useful bytes. Existing validators'
120*count checks must remain strict for historical constant mode. Variable
validation needs bounded lengths, exact supplied-value accounting and native
read/scan content checks, not just deleting the constant-byte assertion.

## Queued execution contract

After all12 cache-frontier arms complete/validate and release the machine, build
only the common driver using frozen source. Reuse exact qualified adapter objects
and native libraries. Rebuild all common objects because Metrics/ObservedDB layout
changed. Run both new offered and existing closed-loop regression gates, then
Zipfian fake-engine headroom checks at1.2M C and900k mixed offered/s for BOTH value
models. Those checks are not database performance or content claims. Failed gates
halt the successor without killing/retrying existing measurements; diagnose them.

Native qualification: one4096-record binary-content/grow/shrink/reopen check per
engine, then fresh10M offered C/mixed/C for both models on all engines. Compare
exact loaded field-length histograms and offered request hashes across engines.
Only then12fresh5B runs: two models × C/mixed × AxiomON/Rocks/Splinter, serial.
Same96service/16load workers, seed2026092601, six180-second offered-rate steps,
queue65536, WALoff/directIO; Axiom608MiB pipeline/.025FPR/64KiBfloor+sharing,
Rocks64KiB one-shard cache, Splinter6GiB unified cache and prior background settings.
No gratuitous constant rerun; reuse96-worker controls and disclose the new driver
instrumentation. Extra size telemetry is enabled only for variable profiles,
so CPU comparisons against old constants include this instrumentation difference.

## Measurement invariants

- Exact field-length histograms for loaded/supplied/returned payload, including
  observed mean,p50,p95,p99,p99.9,max. Verify load distribution against the model;
  do NOT demand accepted mutation sizes stay unbiased under overload.
- Native-call latency by supplied point-value or returned point/scan payload-size
  group, using the SAME inner call duration as existing metrics. Scan latency is
  for an entire scan, not latency per returned row. Coarse latency quantiles are
  reported as log2-microsecond intervals, never mislabeled as exact HDR values.
- One private counter set per client and admission phase, merged only after join;
  no shared per-row atomics, extra engine calls, per-operation allocation by these
  counters or copied payloads. Report allocated telemetry bytes in configuration
  and include them in measured whole-process HWM. Existing per-class HDR remains.
- Every native call/latency/byte total reconciles with the size groups. Exact field
  lengths are checked against the supported alphabet, not just min/max. Byte
  ledgers conserve offered=accepted+rejected and accepted=completed; returned-byte
  differences under mixed concurrency/rejection are retained, not coerced equal.
- Value lengths are immutable request metadata and do not increase queue slot
  size; deferred static_assert enforces this. Length/arrival/key RNGs independent.
- Native tests exercise both ordinary Update and explicit client Read+Update;
  no atomic RMW, crash recovery or power-loss claim is implied by clean reopen.

Missing Gets, key-length/prefix variation, larger/blob values, scan endpoints,
MixGraph, aging, durability and headline repetitions remain unfinished afterward.
