# Fixed-count growth of an existing database

The remote test completed three hours at one billion records: 8,208,122,768 reads
and 8,208,217,386 updates, about 1.520 million operations per second. Its next
stage attempted four billion ordinary inserts with the same 96 callers and
database settings. The legacy YCSB acknowledgement tracker repeatedly threw
`Not enough window size`, followed by process exit signal 11. Its circular
window has 65,536 slots; sufficiently delayed lower-key inserts can be overtaken
by callers wrapping those slots. The worker exception handler calls `exit(1)`
while other threads are active. Without a core dump, the exact cause of the
subsequent signal is not established.

The independent `growth.records` driver appends a fixed contiguous key interval
to an existing keyspace. It retains the common key/value generator and database
adapter, gives each caller a disjoint uint64 range, checks every Insert status
and joins all workers before cleanup. Pure insertion needs no intermediate
readable-key frontier, so this mode uses no acknowledgement window. Completion
is valid only when every assigned insert succeeds and adapter call counts match.
Mixed workloads and the existing A/E driver remain unchanged.

Use `-run`, `recordcount=EXISTING_COUNT`, `growth.records=ADDED_COUNT`, and a fresh
`growth.output=ABSOLUTE_JSONL_PATH`, with insert proportion one and other
operation proportions zero. Worker, allocator, routing, cache, memory and raw
storage settings remain the established profile. This is a scale-test driver;
its throughput must not be substituted into previous YCSB comparisons.

`test_growth_driver` deliberately holds the first caller while others complete
more than twice the former window size. It checks exact hashed uint64 key
coverage above five billion and near the uint64 limit, rejects overflowing
ranges before opening the DB, and checks error/exception cleanup. Build it
explicitly from the YCSB CMake project and supply a fresh absolute result path.
It is excluded from ordinary benchmark builds.

The native check reopened an established Directory correctness fixture, kept
its original 1,000 records, appended 131,077 records with 96 callers and reopened
to read all 132,077 keys. Both directed and native checks passed in
`growth-driver-v1`. This is not a successful five-billion-record campaign.

The final executable links the qualified reader core from
`record-reader-qualification-v3`. Its explicit CMake test target, delayed/error
cases, runtime loader and reopen/read of all 132,077 fixture keys passed in
`growth-driver-final-v1`. The prepared restart archive is
`remote-production-v1/restart-v4/axiom-scale-restart-v4.tar.gz`; it contains the
executable, bundled runtime library, unchanged profile and qualification records.
It has not been deployed. No automatic launcher/reset is included because the
remote database state and contiguous growth frontier are unknown.

The failed remote controller preserved the database and stopped without retry
or reset. Its collector copied and hash-verified the logs, then scheduled host
shutdown for 2026-11-07 04:43:45 UTC. SSH was already refused during shutdown;
raw-device persistence across that shutdown is unverified. Restart requires
external instance action, a new boot/device-state check, and a known starting
keyspace before any append. The user's subsequent 2026-11-07 instruction forbids
automatic machine shutdown, including the earlier hard-deadline timer. Preserve
2026-11-08 23:35 UTC as a workload deadline only. Cancel the assistant-created
`axiom-machine-budget-20261107.timer` and pending OS shutdown, and verify that
cancellation before restarting tests. The host remains unreachable, so remote
cancellation is not yet verified. The v4 payload contains a cancellation helper;
the older v3 payload is superseded and must not be deployed.

The replacement collector copies and hash-checks evidence without sending a
shutdown command. It is syntax checked but has not run against a restarted host.
The three earlier local collector/launch entry points are disabled; exact
historical source is preserved in `no-machine-shutdown-20261107`.
