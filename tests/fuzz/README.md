# Parser input tests

These seven optional targets feed generated and mutated byte sequences to the
real varint, record-header, page-header, WriteBatch, complete WAL and namespace
registry and range-deletion sidecar parsers. They check
decoding contracts and run with coverage instrumentation, ASan and UBSan.
They do not change the production library's compiler flags or benchmark settings.
An eighth target, `options_file`, is available when the pinned JSON include
directory is supplied as `AXIOM_FUZZ_JSON_INCLUDE` (or by the parent project).
The parent project also exposes `runmeta` when `AXIOM_BUILD_FUZZERS=ON`, because
the complete run reader uses the engine's filesystem/extent helpers.

Build with Clang and the project's pinned xxHash source:

```sh
cmake -S tests/fuzz -B /absolute/path/to/parser-build \
  -DCMAKE_CXX_COMPILER=/absolute/path/to/clang++ \
  -DAXIOM_FUZZ_XXHASH_INCLUDE=/absolute/path/to/xxhash-source
cmake --build /absolute/path/to/parser-build -j2
```

Alternatively, enable `AXIOM_BUILD_FUZZERS=ON` in a separate Clang project build.
It defaults to OFF. The standalone build avoids rebuilding the engine.
Copy each seed corpus to a fresh result directory so generated inputs do not
modify the repository or a previous run:

```sh
mkdir -p /absolute/path/to/new-results/varint
cp -a tests/fuzz/corpus/varint /absolute/path/to/new-results/varint/corpus
/absolute/path/to/parser-build/fuzz_varint \
  /absolute/path/to/new-results/varint/corpus \
  -runs=100000 -seed=1 -timeout=10 -max_len=4096 \
  -artifact_prefix=/absolute/path/to/new-results/varint/
```

Use the corresponding `record_header`, `page_header`, and `write_batch` target
and corpus names for the other cases. Serialize resource-intensive local work
with `/mnt/nvme1/.axiom-benchmark.lock`. Keep input hashes, command lines, output,
exit status and any failure artifacts. Reproduce failures before changing code;
preserve the original failed result when checking a correction.

On 2026-11-06, the varint target found that `90 80 80 80 00` (2^32) was accepted
as zero by the uint32 decoder. The decoder now rejects payload bits beyond
uint32 capacity. `varint_bounds` adds deterministic overflow, truncation and
boundary checks. All four targets then passed 100,000 executions each; seven
focused native checks also passed. The one-byte decoding path's machine code
was unchanged. These results are not a new A/E performance measurement.

Coverage is bounded: the original page and record targets check headers.
The complete SST stream reader target described below adds full-record coverage;
neither replaces the broader production testing plan.

The `wal_frame` target added on 2026-11-07 runs the complete production recovery-log
reader with a test-only read-only memory file. It exercises both strict and
tolerant-tail policies, checks complete batch callbacks, sequence/result bounds,
descriptor closure and input immutability. Input mode zero supplies a raw file;
modes one and two wrap arbitrary batch/point payloads with valid checksums to
reach semantic decoding. Its qualified command uses `-max_len=65536`; 100,000
inputs passed with ASan/UBSan. The adapter is linked only into this executable;
it does not replace production storage code. Actual Directory/pool file I/O is
covered separately by `test_file_input_model`.

The `column_family_registry` target exercises the complete registry reader. It
supplies arbitrary files and current-format envelopes with repaired checksums,
compares ordinary reads against short/interrupted reads, checks that rejection
preserves the previous registry state and input bytes, and roundtrips accepted
entries through the current writer and reader. Seeds include live/pending/dropped
entries, binary names, maximum IDs, TTL values and operator bindings. The same
100,000-input command with `-max_len=65536` passed with ASan/UBSan. Its memory-file
adapter is test-only; the Directory/pool file checks remain separate.

The `options_file` target covers complete OPTIONS envelopes, checksum-repaired
JSON payloads and CURRENT_OPTIONS pointer files. It compares full reads against
short/interrupted reads, verifies that errors leave every caller option intact,
preserves runtime clock/policy bindings, checks registry-authoritative TTLs and
roundtrips successful loads through the writer. Its 100,000-input ASan/UBSan
check used the existing pinned nlohmann/json headers:

```sh
cmake -S tests/fuzz -B /absolute/path/to/parser-build \
  -DCMAKE_CXX_COMPILER=/absolute/path/to/clang++ \
  -DAXIOM_FUZZ_XXHASH_INCLUDE=/absolute/path/to/xxhash-source \
  -DAXIOM_FUZZ_JSON_INCLUDE=/absolute/path/to/nlohmann-json-source/include
cmake --build /absolute/path/to/parser-build --target fuzz_options_file -j2
```

Use a fresh copy of `corpus/options_file` and the same bounded command above.
The target operates only on test-owned memory files, never a real database.

The `range_tombstone` target checks complete sidecar decoding, checksum-repaired
payloads, canonical writer roundtrips and preservation of an accepted image
after a failed replacement. The `runmeta` target writes only a temporary
correctness-fixture metadata file, invokes the complete production reader and
checks failed-output/input preservation. Its initial range-only corpus could
also reach other version/count/length branches through mutation. Both passed
100,000 inputs. The run-metadata qualification instrumented the metadata, codec
and heap-accounting objects and reused qualified native filesystem dependencies;
it does not claim an instrumented whole engine.

The run-metadata corpus now also includes 24 seeds from twelve retained real
metadata files: eight version-3 files written by pinned main commit
`2acfe68e0e8397decf969c46c7cfc0e9e1d6255b`, and four version-8 files produced by
clean or interrupted-upgrade recovery. Each file has raw/checksum-repaired input
variants. `runmeta_historical_sources.json` records source and seed hashes.

Set `AXIOM_RUNMETA_EXTENT_FIXTURE` to the absolute path of `runmeta_extents.txt`
when exercising these seeds. The test creates sparse files with recorded SST
sizes because the real metadata loader validates committed physical extents.
Shared legacy filenames use their largest recorded size. These files support
metadata stat checks only; SST record decoding remains a separate test. The
original golden, interrupted and upgraded database files are never modified.

The parent fuzz build exposes an explicit `verify_runmeta_corpus` target. It
checks that all 24 historical seeds are accepted, rather than only reaching a
rejection path. Supply a fresh absolute output directory followed by the
`corpus/runmeta/pinned-main-*` and `corpus/runmeta/current-*` seed paths, with the
extent environment variable set. This native acceptance check, the expanded
seed pass and another 100,000 ASan/UBSan generated inputs passed in
`historical-runmeta-corpus-v2`. The initial missing-extent fixture failure is
retained separately. This covers versions 3 and 8 and these layouts, without
claiming an archive of every historical metadata version.

The parent project's `fuzz_api_model` target decodes 16-byte instructions into
public API operations and checks them against the independent ordered-map model.
It covers writes, batches, snapshots, flush/compaction, reopen, MultiGet,
iterators, column-family administration and transactions. Each instruction is
followed by a model check; each program ends with verification and reopen.
Set `AXIOM_API_FUZZ_ROOT` to an existing absolute artifact directory. Failed
programs retain their exact bytes, replayable JSON trace and database there;
successful fixtures remove only their own temporary directory.

Bounded qualification on 2026-11-07 used the existing 16-key, two-snapshot,
12,000-byte-value correctness fixture with WAL enabled and Directory storage.
The seed pass and 128-execution generated-input pass completed 146 valid
program executions and 1,052 model steps, covering all twelve operation classes. Inputs
shorter than one instruction perform no database work and are not counted as
valid programs. The whole engine used ASan/UBSan; coverage-guided instrumentation
was on the frontend/model. The mixed GCC-core/Clang-frontend qualification linked
Clang's C++ UBSan runtime explicitly after an initial link-only failure; no
sanitizer checks were disabled. Evidence is in `api-model-input-v2` under the
20261104 production continuation artifact root. This bounded run does not replace
the larger model campaign or a historical/layout seed corpus.

The parent project's `fuzz_sst_record` target invokes the actual SST stream
reader on test-owned files, comparing `Next` and `NextView`. It includes legacy
and typed records, legacy and checksummed pages, raw files, checksum-repaired
payloads, canonical records with an exact key/value/type/sequence model and
mutated records. One-page chunks exercise refill decoding; whole-image chunks
exercise borrowed views. Accepted outputs and terminal errors must agree, and
the input file must remain unchanged. Set `AXIOM_RECORD_FUZZ_ROOT` to an existing
absolute artifact directory; failed inputs retain the current SST there.

The 60 seed files include page-spanning values and five/six/ten/eleven-byte zero
encodings. A directed six-byte legacy zero exposed a copy/view disagreement
after the first generated campaign; the corrected reader passed all seeds and
100,000 further executions with `-seed=1 -timeout=10 -max_len=65536`.
Evidence: `record-reader-qualification-v3`. The reader and parser objects used
coverage instrumentation and ASan/UBSan; their remaining engine dependencies
were qualified native objects. This is not whole-engine sanitizer coverage.
Six existing native reader/extent/corruption tests accompany it. Cross-file
records are checked by the directed native test, separately from this target.

The broader historical metadata/layout seed corpus remains open.
The seeded complete-file tests described in
[model-testing.md](../../docs/production/model-testing.md) add bounded coverage
for those files without claiming exhaustive format/version exploration.
