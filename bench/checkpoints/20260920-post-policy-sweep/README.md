# Detached latest-policy A/B/C/D/F validation

Authorized 2026-09-20 after the bottom-inclusive E candidate completed. Runtime
bundle: `/home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI`.
It contains the exact E-tested frozen engine, immutable campaign.json,
controller/child scripts, source/test provenance, launch command and checksums.
All results and checkpoints are on root; only synthetic raw payload is on NVMe.

Order A -> B -> C -> D -> F; fresh 5B each, 1B A/B/D/F and 500M C, 16/96
clients, 64KiB microcache. Uses the existing runner/progress templates in
`../20260919-young-run/`, extended for A/C/F without changing the shared YCSB
harness. F progress counts transactions, retaining separate read+update calls.

Each arm is an independent tracked user service. The persistent controller
only launches its successor after exact terminal identity, validation, absent
processes, permission restoration and hashes; no retries or automatic stops.
Before each successor, it writes a new predecessor-bound run identity. Failed
or ambiguous arms halt the queue. The existing raw-device safety/stop guard
remains mandatory; no historical stop authorization transfers to a new child.

Run-local `campaign-status.json` reports the active exact child and completed
comparison ratios. Per-arm `comparison-vs-original.json` includes all-phase
resource accounting; B/D also produce `comparison-vs-young.json`. This reuses
archived controls, never launches new ones. Negative performance is reported;
validation/bound failures halt. No engine changes while the sweep runs.

Local tests (no device/systemd mutation):

```
python3 bench/checkpoints/20260920-post-policy-sweep/test_controller.py
python3 bench/test_compare_fold_policy.py
```

The frozen bundle's `python3 controller.py --check` is read-only. Its
launch-command.sh is one-shot and refuses a previously used queue. Do not rerun
it to resume a failed/active campaign; inspect the tracked state first.
