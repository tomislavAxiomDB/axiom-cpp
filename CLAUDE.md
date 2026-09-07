# Working agreement — axiom-cpp

These are corrections the author has had to repeat. They override default behavior.

## 1. Replies the author must SEE go at turn end; work continues only within a turn

Two facts (2026-08-05, three unseen answers in one session) define the discipline:
- Text between tool calls DOES render in the scrollback (author demonstrated it) but
  has near-zero salience in live flow — a paragraph sandwiched between tool blocks
  and monitor notifications goes unseen. The one guaranteed-salient position is the
  FINAL message of a turn, with no tool calls after it. (An earlier claim here that
  interleaved text is "not shown" was a mechanism story asserted without evidence —
  rule 2 applies to harness behavior too.)
- Ending a turn pauses all work until the author replies or a background event (task
  completion, monitor event) re-invokes the agent. Auto/permission mode removes
  approval prompts; it does not grant extra turns.

Therefore:
- Forward-looking sentences mid-turn are fine WHEN the action follows immediately in
  the same turn — they are breadcrumbs, invisible and harmless.
- Anything the author must SEE goes at the end of a turn, nothing after it.
- Time turn-ends to coincide with in-flight background work (a build, a run, a
  monitor): the completion notification resumes the loop, so visible updates cost no
  momentum. During long pure-editing stretches, batch edits within the turn and
  surface visible status at the next background boundary.
- Never end a turn promising an action with NO re-invocation armed — that promise
  cannot keep itself. (Original failures: "re-running it now" with no command issued;
  an instrumentation split described as implemented while the run emitted
  `fqmx=0.0us/0`; "now integrating it into Memtable" with no edit following.)
- Report completed actions in PAST tense with their output.

## 2. Measure before proposing a mechanism

State a number or say "unknown". Do not advance a mechanism story that sounds coherent
before the measurement exists. In one session four successive explanations for one 2x read
deficit were advanced and refuted: the absl rehash, an exclusive `active_set_mutex_`
acquisition, CPU/lock cycles, and the device write shape. Building the instrument first
(`kGetFqmx`/`kGetProbe`) answered it in one run.

Corollary: **perf samples ON-CPU time and cannot see a blocked thread.** Blocked time is
in the `blk[...]` window fields (`mtlock`, `bp`, `setmx`, `walring`). Never exonerate a
lock with a cycle profile.

## 3. Before any ratio or comparison, state both sides' population, phase, and units

Most wrong conclusions here came from comparing incompatible quantities: a
sweep-dominated cumulative mean against churn windows (43M idle-device reads vs 2M under
load); a quiesced sweep from early in a session against a churn window hours later on a
device whose read ceiling transiently halved; app-side MiB/s against fio's decimal MB/s.

## 4. Benchmark protocol on this box is not optional

- **Serial only.** `pgrep` before every timed run. Two concurrent runs invalidate both.
- **Reuse existing controls; do not automatically rerun them.** The author
  explicitly rejected repeated fresh controls on 2026-09-07. Select the closest
  valid existing baseline with matching scale, workload, cache/durability settings,
  and relevant engine configuration. Report differences and device-state uncertainty
  honestly; they are not automatic authorization for another control. A fresh
  control requires the author's approval, with the specific comparison gap and
  decision it would resolve explained first. Adjacent same-binary pairs can improve
  attribution but are not a mandatory ritual. Device state can move churn 7.5%
  between identical configs; Rmax has spanned 265-386 MiB/s within a session.
- **Bracket every arm** with `bench/fiocal.sh` (see `bench/bracketed_ab.sh`). Never carry
  a device constant across sessions — the frontier was quoted at 1.651 for days when the
  device offered 1.908.
- **Never calibrate a ceiling with a rate-limited job.** That produced a bogus 647 MiB/s
  combined ceiling; the real one is ~749. Rate limiting IS correct for tracing a curve.
- **Ship/no-ship on the UNINSTRUMENTED build.** Instrumented is slower and can sit in a
  different bottleneck regime: one fix measured +9.9% instrumented and +0.011% noinst.
- **Chained scripts must gate the run on the build** (`build || exit 1`) and wipe fixed
  test dirs (`rm -rf build/test-data`) — a stale dir produced a false gate failure that
  looked exactly like a regression in the change under test.
- Use tracked background tasks, not `nohup`, so runs can be listed and stopped by ID.
  `bench/run_ycsb_400m_aligned_postload_matrix.sh` defaults to a transient
  `systemd --user` service for exactly this reason; do not set
  `YCSB_POSTLOAD_FOREGROUND=true` for a long run. Its launch line reports the
  unit name. Inspect it with `systemctl --user status UNIT` and
  `journalctl --user-unit UNIT`, or stop the complete process group with
  `systemctl --user stop UNIT`. The `ubuntu` user must retain login lingering
  so the unit survives SSH and browser-session loss.

## 5. Report numbers, always

Every status carries the concrete figure and its baseline. No bare acknowledgements. Arm
granular monitors on long runs (window metrics, `gseg`, forensics, and failure
signatures) — but do not let progress ticks displace the task.

## 6. Hard constraints on this project

- The TRLMap's structure, resident memory usage, transient-memory inflation
  bounds, and the tiering/leveling structure **do not change**. This is not a
  blanket ban on TRLMap implementation changes: compaction may use the existing
  transient workspace more efficiently within those same bounds (author
  clarification, 2026-09-07).
- Do not add memory that scales with item count. Per-config or per-cursor bounds are fine.
- The block cache is deferred by the author until disk saturation is demonstrated. Do not
  re-propose it.
