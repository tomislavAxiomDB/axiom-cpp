# Recorded checksum qualification and benchmark tooling

This directory preserves the exact scripts, profiles, build recipes, qualification
records and comparison inputs used for the completed TX → A5B → E5B sequence.
`manifest.json` maps every copied file to its original absolute path and SHA-256.
`packet/` mirrors the final checksum packet; `inputs/` preserves inherited tools
and control records at their original path below the filesystem root.

Verify this snapshot and the repository's qualified source without running a
benchmark or opening a database:

```sh
python3 bench/checkpoints/20261027-page-checksums/reproduction/verify_snapshot.py
```

The original scripts are host-specific records. Their paths, namespace identities,
source hashes, device serial, retained-pool checks and measured configuration are
deliberately unchanged. Do not execute them from this copied directory or reuse a
completed namespace. The two post-measurement documentation changes and the main
integration update are recorded separately; the original launch guards correctly
reject a working tree that differs from their frozen snapshot.

For a new run, prepare a new packet and owned namespace using these recorded build
and launch recipes, retain the effective-profile checks, and bind new source and
binary hashes. Use the established nonblocking benchmark lock and run TX, A and E
serially. A configuration change still requires the user's explicit approval.

- `packet/qualification-{release,sanitizer}.json` records the exact selected tests,
  CMake options and commands. Each suite passed all 107 tests. These are bounded
  correctness fixtures, separate from the representative profiles.
- `packet/benchmark-build.json` and `packet/native-build.json` retain compiler/link
  recipes and binary identities. The shared YCSB sources are tracked under
  `third_party/YCSB-cpp`; no shared harness change was made for checksums.
- `packet/launch-commands.json`, `packet/{tx,a5b,e5b}/plan.json`, the TX profile
  locks and A/E property files retain the measured settings and launch sequence.
  A/E each load 5B records; their operation counts are 1B and 200M respectively.
- The guarded runners, inherited lifecycle code, comparison scripts, all selected
  control summaries and the exact-final-core compatibility results are included.
- Large raw resource logs, storage catalogs, compiled executables and build
  dependencies remain in their original archive/build paths. The five large or
  binary inputs in the sealed dependency closure are explicitly listed with
  hashes in `manifest.json`; per-arm archive receipts identify the full packets.
  This is not a self-contained portable benchmark distribution.

The complete original packet is
`/mnt/ebs-archive/axiom-page-checksums.20261027`. The accepted performance analysis
and its limitations are in the [checkpoint report](../README.md).
