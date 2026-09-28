# Two-hour MixGraph aging reference

User authorization 2026-09-27: two hours per engine, then explicitly choose
MixGraph instead of the older synthetic mixed profile. Fresh5B Axiom sharingON,
RocksDB, SplinterDB serially. Reuse the exact binaries and native/model/generator
qualification from /home/ubuntu/axiom-mixgraph-build.otas8dp2; no engine changes.

Extend each of the initial six Poisson offered-rate steps from180s to1200s:
100k,200k,350k,500k,350k,200k tx/s. Total7200s workload per engine, excluding
fresh load, accepted tail and cleanup. Same seed2026092601,16load/96service,
WALoff/directIO,83/14/3Get/Put/Seek,48-byte keys,43-byte initial fields, variable
update fields0..1024 and scan lengths with explicit zero-Seek correction.
Same105-byte initialKV, Axiom608MiB pipeline+64KiBfloor/FPR.025, Rocks64KiB
blockcache, Splinter6GiB unifiedcache. See original MIXGRAPH.md for adaptation
details. Not a literal published diurnal curve or new engine optimization.

Question: how do completion rate, per-class tails, overload recovery, maintenance
and resource usage evolve over longer plateaus and a two-hour overwrite history?
Retain every sample, rejection, native failure, cleanup and producer qualification
result. Rate steps confound direct before/after aging comparisons; compare
matched rates and their within-step progression with that history caveat.
Lower arrival-capped steps do not establish maximum capacity. Two hours does
not guarantee steady state or multiple major compactions; report actual coverage.
No keyspace growth in this reference. Post-aging reopen remains separate coverage.

Duration-only launch gate: existing parser permits six1200000ms phases and
uses64-bit elapsed times. Test exact schedule/rates in command and validator,
unchanged settings, lifecycle/device guards, and inherited binary qualification.
Prior same-model small native content/reopen and offered-shape tests plus all
three full5B trials are reused; no gratuitous fresh qualification database.

Detached coordinator fails closed on validation errors, never automatically
stops/retries a native run. Frozen packet, inherited qualified binaries, tracked
identities, root-resident logs/manifests. Retire only the exact completed older
Rocks scratch DB through its owner/device/open-file/archive guards. Existing
46 sensitivity trials remain deferred. No commit/push authority.

User addition: follow this reference with explicitly labeled extended realism
coverage: new inserts, highly variable key AND value lengths, variable-size
initial load and size-growing/shrinking updates. Original MixGraph only varies
updated values, not key lengths or initial fields. The extension needs a shared
ordered-key encoding, deterministic request definition, equivalent successful
read/scan semantics, bounded generator memory and native content/reopen tests
before5B. It is not silently part of this unchanged MixGraph reference, and no
unqualified extended run may be launched. Keep this objective in the active
checkpoint and finish its implementation/qualification as the next task.
