# Typed point-probe bound

The queue/delete measurement qirje3vb completed its first full validation in
331.34 seconds. Its second point validation after reopen had completed only
3.32M of 5M checks after 1565 seconds, without a mismatch. Passive process
counters show continuing physical reads; four validation workers are waiting
for block I/O. This is not yet an attributed cause or a performance acceptance.
The agent ended the standalone candidate at 01:03:57Z. Native status is
FAILED/-15 and only one complete validation passed. Its final progress was
3,441,920 checks at 2365.044 seconds; process reads reached 530,145,603,584 bytes.
All evidence is retained. No new representative repeat is launched.

Source review identified a concrete candidate: the typed Get decoder keeps
starting new records until the end of the selected fence chunk after a miss.
Unlike the legacy short equal-length miss path, it can turn a false-positive
candidate into a read of the remaining chunk. It also reads every skipped
value's continuation bytes. A fence chunk can contain many pages even though
find_candidate_page has selected the last record-start page whose fence is at
or below the requested key.

The database_get_probe fixture forces one
absent key between the first two records through exactly one disk candidate,
with a chunk larger than 32 pages. It requires one page read, present-key byte
correctness, both format versions, alignment modes and clean reopen. Build-30
succeeded; tests-30 failed before the decoder fix with `false-positive candidate
read 69 pages instead of its single selected page`. The database remains at
`/mnt/nvme1/axiom-get-probe-2389777`. This establishes the local amplification
path; it does not alone attribute every difference in the full measurement.

The source fix bounds record starts to the selected page, preserving continued
decoding of a matching key, tag, length and value across pages. Reuse the
existing database_get_continuation fixtures for those boundaries and retain
strict truncation errors. No routing representation, extra per-key memory,
new control, profile or benchmark repeat is needed for this decision. It also
skips nonmatching value payloads without reading their continuation pages.
Build-31 succeeded. Tests-31 passed the page bound, all existing Get continuation
cases, Delete, Scan and the six batch/sequence/codec gates (10/10 total,
112.62 seconds). No representative queue repeat has been run.
