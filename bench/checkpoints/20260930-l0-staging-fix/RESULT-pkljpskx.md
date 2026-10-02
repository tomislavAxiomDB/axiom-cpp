# 5B run pkljpskx — C2 + L0 staging fix only (no release, no escape)

- Code: /home/ubuntu/axiom-l0-staging-fix (branch fix/l0-staging-dependency, uncommitted, base 6aa99bb);
  build /home/ubuntu/axiom-l0fix-qual.20261001.TP9ziR9n (QUALIFIED 33/33, legacy+paced gates, native paced).
- Mode AXIOM_OPTIONAL_COMPACTION_MODE=paced. Launcher run_fix.py; root /home/ubuntu/axiom-l0fix-run.20261001.pkljpskx.
- Started 2026-10-01T05:39:35Z, finished 08:13:07Z. Raw /dev/nvme2n1 restored root:disk 660 (permission_restore=PASS).
- No fiocal bracket (5B raw-device run). Controls: existing first C2 (g5uh29i0), C2 repeat (3t5nfqc0),
  original (x0nnr9_k); h7pi3mmj = same engine + inert release hooks.

## Get response mean / p99 (ms), from summary.json

| phase | pkljpskx | h7pi3mmj | first C2 | C2 repeat | original |
|---|---|---|---|---|---|
| 100k  | 0.43 / 3.2  | 0.42 / 2.7  | 0.47 / 3.0  | 0.41 / 3.3  | 0.98 / 6.6 |
| 200k  | 0.36 / 0.68 | 0.31 / 0.57 | 0.37 / 0.58 | 0.44 / 0.67 | 4.67 / 202 |
| 350k  | 27.68 / 236 | 24.87 / 236 | 31.63 / 240 | 28.33 / 238 | 17.01 / 394 |
| 500k  | 181.4 / 269 | 181.6 / 265 | 183.8 / 278 | 184.3 / 277 | 184.5 / 430 |
| r350k | 34.27 / 244 | 37.54 / 248 | 30.37 / 243 | 32.80 / 247 | 24.24 / 496 |
| r200k | 0.50 / 1.1  | 0.68 / 0.70 | 0.45 / 0.55 | 0.76 / 0.76 | 11.83 / 486 |

Rejected %: 350k 1.20 (C2 1.53/1.19, orig 2.33); 500k 27.68 (C2 28.59/28.80); r350k 1.76 (C2 1.38/1.47, orig 3.49).
Scan mean 350k 29.8 ms (C2 33.8/30.5, orig 19.0).
Completed 1,861.5M (C2 1,856.3M / 1,856.0M, orig 1,839.7M). Load 1931.5 s (C2 1969.4/1926.5).
Cleanup 7.44 s. Max RSS 10.11 GB (C2 9.99/10.11). Offered stream hash 8670319918756205816 (same as controls).

## Reading

- Same engine twice (pkljpskx, h7pi3mmj): 350k 27.7 / 24.9 ms vs C2 31.6 / 28.3; r350k 34.3 / 37.5 vs C2 30.4 / 32.8.
  Average of 350k and r350k: fix 31.1 ms, C2 30.8 ms. No net change versus C2; the original's 17 ms gap remains.
- 350k overload windows coincided with tier-2 optional folds of 18.6, 22.2, 27.2 GB; r350k with 46.8 and 54.7 GB.
  (The [optional-compaction-io] line prints at job completion.)

## Validation

- validation=FAIL, exit 1: verify_fold_policy.py "changed claim or retry after output allocation".
  Deterministic, identical to h7pi3mmj: tier-3 fold claim (resident 57) retried at run.log line 45884 after
  alloc-out bucket-36 = L0 merge of bucket-0..7 into tier 1 (the concurrency the fix permits). The fold then
  allocated its own output bucket-56 once and committed. 5 claims, 1 commit.
- Skipped checks run offline (read-only, outputs in session scratchpad): verify_workspace PASS, verify_cache_mode
  (sharing=true) PASS; sizing/pressure/paced-mode config lines present. summary.json data validation OK.
- Whether the checker's "even an unrelated allocation" rule or the fix ordering changes is the author's call.

## Checker corrected (2026-10-01, author: "correct it to match the intended performance")

- New verify_fold_policy.py here. Only the retry rule changed: an alloc-out between identical claim retries is
  legal when it is paired with that merge's own `free-inputs ... (out=bucket-N)` completion (next completion of
  that id before the id is allocated again). Unpaired (released/abandoned) allocations, retries after the fold's
  own allocation, changed payloads, ratio/tier violations, missing/duplicate allocations and commits still fail.
- test_verify_fold_policy.py (13 tests): all frozen test_tools.py cases unchanged; new attribution cases;
  original, first C2 and C2 repeat give byte-identical results to their stored fold-policy.json; h7pi3mmj and
  pkljpskx pass with bucket-36 attributed; launcher binding leaves the frozen F-on helper untouched.
- run_fix.py: bind_corrected_fold_checker() replaces the packet's helper copy before inputs are frozen.
- revalidate_fold_policy.py wrote corrected-validation-h7pi3mmj.json and corrected-validation-pkljpskx.json:
  PASS (native exit 0, summary PASS, manifests intact, the frozen failure was the only postprocessing failure,
  workspace/cache/config checks PASS). Result directories unchanged; their status keeps exit 1 / validation=FAIL.
- Two bytecode files my earlier offline checks created in pkljpskx's __pycache__ (08:14Z, not in any manifest)
  were removed.
