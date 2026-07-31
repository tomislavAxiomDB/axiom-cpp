# Working agreement — axiom-cpp

These are corrections the author has had to repeat. They override default behavior.

## 1. Never end a turn with a stated future action

If the last substantive line of a message is "now X", "next I'll X", "starting on X",
"running it now", "integrating it now" — **either the tool call is in that same message,
or delete the sentence.** Report actions in PAST tense with their output.

This is checkable in one glance without reading intent, which is why it is rule one.
It failed three times in one session: "re-running it now" (no command issued), describing
an instrumentation split as implemented when only the enum and reporting existed (the run
emitted `fqmx=0.0us/0`), and "now integrating it into Memtable" (no edit followed).

Root cause: prose and code both feel like "responding", but prose is nearly free and code
is expensive and risky, so the cheap artifact wins. A forward-looking sentence is
*rhetorically* perfect as a closer — it ends the paragraph, so it feels finished. It isn't.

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
- **Adjacent, same-binary arms only** for any comparison. Device state moves churn 7.5%
  between identical configs; Rmax has spanned 265-386 MiB/s within a session and recovers
  when idle, so it is load-dependent, not monotonic decay.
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

## 5. Report numbers, always

Every status carries the concrete figure and its baseline. No bare acknowledgements. Arm
granular monitors on long runs (window metrics, `gseg`, forensics, and failure
signatures) — but do not let progress ticks displace the task.

## 6. Hard constraints on this project

- The TRLMap and the tiering/leveling structure it depends on **do not change**.
- Do not add memory that scales with item count. Per-config or per-cursor bounds are fine.
- The block cache is deferred by the author until disk saturation is demonstrated. Do not
  re-propose it.
