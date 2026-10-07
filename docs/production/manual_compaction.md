# Manual compaction

`DB::CompactRange(begin, end)` compacts cohorts intersecting the half-open key
interval through the existing bottom tier. Omitted bounds cover the default
column family; the family overload targets another live family. Equal bounds
do nothing; reversed/invalid bounds and foreign/dropped handles are rejected.
Whole-run and cohort ownership can expand physical work beyond the interval.

The operation closes and flushes the current L0 generation, lets already
admitted jobs finish, then owns the selected cohorts through publication and
reclamation. Concurrent writes enter later generations under the existing
admission budget. Ordinary reads retain their normal metadata/file leases.
Existing snapshots retain required versions and tombstones; a second call after
release can reclaim them. Filters follow their normal snapshot protection.

A full bottom or upper destination can be rewritten using a detached physical
run identity while preserving its existing logical route. The bounded uint16
identity namespace is separate from routing slots; no routing value, tier,
worker, buffer, or memory contract is enlarged. The existing checksummed `.rbind`
record commits exact input identities with the replacement marker. Recovery
keeps original inputs before that commit and retires exact inputs after it.
Ordinary allocation cannot reuse the bound logical slot; physical identifiers
remain occupied until their files have retired. Namespace exhaustion returns
Busy. Legacy native layouts do not expose this graded-bottom operation.

Gates110/112/113 cover both routing modes, empty-bottom deletion and reuse,
snapshot release, physical version reclamation, binary/family bounds, concurrent
reads/writes, automatic growth after manual replacement, clean reopen, and
crashes on both sides of replacement registration. Generation recovery also
passes on the private prewritten-file backend. These are correctness fixtures;
representative manual-compaction performance has not been accepted.
