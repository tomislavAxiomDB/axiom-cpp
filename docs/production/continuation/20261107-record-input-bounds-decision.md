# Record input allocation bounds

The remaining full-record parser checks identified a specific question:
`SortedRunReader::CopyStreamBytes` resizes its output from the decoded length
before checking whether those bytes exist in the run. Both `Next` and the
`NextView` fallback use this path during compaction and import. A tiny malformed
page can declare a valid uint32 length much larger than its available payload.

The directed check uses the established test-only allocation interceptor to
refuse oversized requests before allocating. Sixteen cases cover key/value
lengths, legacy/typed records, legacy/checksummed pages and copying/borrowed-view
entry points. Eight positive cases retain values spanning multiple pages,
reader refills and SST files. Input files must remain unchanged.

The negative control confirmed sixteen 4,294,967,295-byte allocation requests
from one-page files; the test intercepted every request. All eight legitimate
cross-file cases passed on that core. Evidence is in `record-input-bounds-v1`.
The correction rejects lengths exceeding buffered payload plus remaining physical
run payload before resizing. The bound uses actual extents, supports records
crossing files, avoids overflow and adds no configured size limit. The borrowed
record fast path, prefetch buffers, routing and all resource settings must stay
unchanged. The borrowed path also needed one legacy-padding framing correction:
its 64-bit probe accepted a six-byte zero that the five-byte legacy decoder
rejected. The malformed seed is preserved with its failed result.

Qualification passed: sixteen allocation-bound cases, eight valid cross-file
cases, thirty-two valid/overlong padding cases, six existing native reader and
corruption checks, and the extended seed corpus plus 100,000 generated inputs.
The final generated run instrumented the reader/parser with ASan/UBSan and
reused native filesystem/engine dependencies. Evidence:
`record-reader-qualification-v3`; earlier passing native gates and failed
link/counterexample records remain separate. Representative A/E measurements
precede these reader corrections and do not measure their throughput effects.
