# Qualified stack integrated into main — 2026-10-27

The user requested committing the completed work to main after accepting the
checksum measurements. This integration carries the 15 existing pressure-service
commits and the qualified uncommitted performance, refresh-deletion, WAL recovery
and page-checksum changes, together with their tests and evidence. It preserves
the validated engine and benchmark configuration.

Main previously pointed to `5980e6df76ccb9c216e2e9bae204fcab6fcc993c` and was an
ancestor of pressure-service's `65b0332288d3220180fe152939b6ccf5e4ff8862`.
The complete final production/test snapshot is identified by the checksum
[candidate manifest](../20261027-page-checksums/candidate-manifest.json).
The [verification record](verification.json) binds the integrated source and
documentation. No native source was changed during integration, so the completed
107/107 release tests, 107/107 ASan/UBSan tests, compatibility checks, TX benchmark
and fresh A5B/E5B benchmarks apply to the integrated code. No benchmark rerun was
needed for the commit.

Main had two local documentation changes. Its roadmap is byte-identical to the
qualified branch's roadmap. Its independent evaluation history is preserved
byte-for-byte as [main's pre-integration notes](../20260923-comprehensive-evaluation/history/main-before-20261027-integration.md).
The pressure branch's evaluation history remains in its existing location.
Untracked vendor builds and benchmark archives in the main checkout are not part
of this commit and remain untouched.

The [checksum report](../20261027-page-checksums/README.md) retains positive and
negative performance deltas and the user's acceptance. The
[recorded tooling](../20261027-page-checksums/reproduction/README.md) preserves
the original scripts, profiles, build recipes, controls and qualification records.
Full raw evidence remains in the identified archive paths.

This is a local main integration, not a publication or a claim that the broader
product roadmap is complete. CI/packaging, operational work, C API coverage,
relational and graph layers, and the remaining evaluation are still open.
