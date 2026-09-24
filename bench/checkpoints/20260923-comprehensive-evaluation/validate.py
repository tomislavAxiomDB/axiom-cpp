#!/usr/bin/env python3
"""Static study gates: preserve qualified A--F checks and add exact M1 accounting."""
import argparse
import collections
import json
import math
import pathlib
import re
import sys
import unittest

ROCKS_CONFIG = "ROCKS_CONFIG preset=meta_direct_microcache direct_reads=1 direct_flush_compaction=1 data_block_cache=lru metadata=index_filter_preloaded_in_table_readers foreground_fill_cache=1 block_size=4096 block_align=1 bloom_bits=10 write_buffer_bytes=134217728 max_write_buffers=8 min_write_buffers_to_merge=1 bg_jobs=16 max_subcompactions=4 target_file_size_bytes=134217728 max_bytes_for_level_base=1073741824 l0=4/20/30 pipelined_write=1 write_thread_max_yield_usec=500 write_thread_slow_yield_usec=3 wal_bytes_per_sync=0 max_open_files=-1 levels=8 level_multiplier=8"
ROCKS_CACHE = "ROCKS_MICROCACHE capacity_bytes=65536 num_shard_bits=0 shards=1 strict_capacity_limit=0 cache_entry_metadata_charge=full table_reader_metadata_charge=disabled file_metadata_charge=disabled temporary_pinned_overage=allowed"
MIX = {"A": {"READ": .5, "UPDATE": .5}, "B": {"READ": .95, "UPDATE": .05},
       "C": {"READ": 1.}, "D": {"READ": .95, "INSERT": .05},
       "E": {"SCAN": .95, "INSERT": .05}, "F": {"READ": 1., "UPDATE": .5},
       "M1": {"READ": .6, "UPDATE": .3, "INSERT": .1, "SCAN": .1}}

def mixed_logical_counts(counts, transactions):
    """Only RMW adds a second wrapper call. Native Run ops counts client loops.

    This reconstruction is exact at completion, not an estimate based on the
    requested proportions. Existing gates independently reject every failed call.
    It does not provide RMW latency or prove atomic RMW semantics.
    """
    require(type(transactions) is int and transactions > 0, "positive transaction count")
    require(set(counts) == {"READ", "UPDATE", "INSERT", "SCAN"}, "mixed call types")
    require(all(type(n) is int and n >= 0 for n in counts.values()), "mixed call count type")
    rmw = sum(counts.values()) - transactions
    require(0 <= rmw <= min(counts["READ"], counts["UPDATE"]), "impossible mixed RMW count")
    logical = {"READ": counts["READ"] - rmw, "UPDATE": counts["UPDATE"] - rmw,
               "INSERT": counts["INSERT"], "SCAN": counts["SCAN"], "READMODIFYWRITE": rmw}
    require(sum(logical.values()) == transactions, "mixed logical total")
    for op, share in {"READ": .5, "UPDATE": .2, "INSERT": .1,
                      "SCAN": .1, "READMODIFYWRITE": .1}.items():
        require(abs(logical[op] - share * transactions) <= .001 * transactions,
                "wrong mixed logical proportion: " + op)
    return logical

def require(condition, message):
    if not condition:
        raise ValueError(message)

def fields(line):
    return dict(re.findall(r"([A-Za-z0-9_.]+)=([^\s\]]+)", line))

def check_log(lines, engine, letter, records, operations, *, wal_enabled=True,
              memtable_pipeline_budget_bytes=637534208, memtable_bytes_per_shard=None,
              rolling_bottom=False, target_fpr="0.05", cache_share_pipeline=False):
    require(type(wal_enabled) is bool, "WAL policy must be explicit boolean")
    require(type(rolling_bottom) is bool and (not rolling_bottom or engine == "axiom"),
            "rolling-bottom mode requires an explicit Axiom boolean")
    require(type(memtable_pipeline_budget_bytes) is int and memtable_pipeline_budget_bytes > 0,
            "positive explicit memtable pipeline budget")
    require(memtable_bytes_per_shard is None or
            (type(memtable_bytes_per_shard) is int and memtable_bytes_per_shard > 0),
            "positive explicit memtable shard size")
    require(target_fpr in ("0.05", "0.025", "0.0125"), "explicit supported FPR target")
    scalars = collections.defaultdict(list)
    tagged = collections.defaultdict(list)
    final = {}
    running = False
    for line in lines:
        line = line.rstrip("\n")
        require(not re.search(r"FATAL:|terminate called|Assertion .*failed|Segmentation fault|AddressSanitizer|runtime error:", line), "fatal diagnostic")
        if line.startswith("Run threads:"):
            running = True
        m = re.match(r"((?:Load|Run) (?:threads|runtime\(sec\)|operations\(ops\)|throughput\(ops/sec\)|cleanup\(sec\))): ([^ ]+)\s*$", line)
        if m:
            scalars[m[1]].append(m[2])
        blocks = re.findall(r"\[([A-Z_-]+): Count=([0-9]+)([^\]]*)\]", line)
        for op, count, _ in blocks:
            require(not op.endswith(("_FAILED", "-FAILED")) or int(count) == 0, "failed " + op)
        beat = re.search(r"([0-9]+) operations;", line)
        if beat:
            counts = {op: int(n) for op, n, _ in blocks}
            require(len(counts) == len(blocks), "duplicate histogram")
            require(sum(counts.values()) == int(beat[1]), "heartbeat/histogram mismatch")
            final["run" if running else "load"] = (int(beat[1]), counts, line)
        for prefix in ("AXIOM_CONFIG ", "[config] page_cache_bytes=", "[axiom-cache] phase=foreground ",
                       "[axiom-ycsb-read-failures]", "[axiom-wal-sync]", "[axiom-wal-write-pipeline]",
                       "[axiom-storage] phase=settled ", "[axiom-scan] phase=foreground ",
                       "ROCKS_CONFIG ", "ROCKS_MICROCACHE ", "ROCKS_MEMORY ", "ROCKS_STATE ", "ROCKS_WAL ",
                       "[rocksdb] WaitForCompact(flush=true,close_db=true)"):
            if line.startswith(prefix):
                tagged[prefix].append(line)
    metrics = {}
    for phase, count, threads in (("Load", records, 16), ("Run", operations, 96)):
        for key in ("threads", "operations(ops)", "runtime(sec)", "throughput(ops/sec)"):
            name = phase + " " + key
            require(len(scalars[name]) == 1, "missing/duplicate " + name)
            value = float(scalars[name][0])
            require(math.isfinite(value) and value > 0, "invalid " + name)
            metrics[name] = value
        require(metrics[phase + " threads"] == threads, phase + " client count")
        require(metrics[phase + " operations(ops)"] == count, phase + " operation count")
        ratio = metrics[phase + " throughput(ops/sec)"] * metrics[phase + " runtime(sec)"] / count
        require(abs(ratio - 1) < .0001, phase + " throughput arithmetic")
    require(len(scalars["Run cleanup(sec)"]) == 1, "missing/duplicate cleanup")
    cleanup = float(scalars["Run cleanup(sec)"][0])
    require(math.isfinite(cleanup) and cleanup >= 0, "invalid cleanup")
    metrics["Run cleanup(sec)"] = cleanup
    require("load" in final and "run" in final, "missing final heartbeat")
    load_total, load_counts, _ = final["load"]
    require(load_total == records and load_counts.get("INSERT") == records, "load insert count")
    require(all(n == 0 for op, n in load_counts.items() if op != "INSERT"), "unexpected load operations")
    total, counts, heartbeat = final["run"]
    active = {op: n for op, n in counts.items() if n != 0}
    require(set(active) == set(MIX[letter]), "unexpected workload operation types")
    # F is N transactions but N reads plus ~N/2 updates. Never report 1.5N txns.
    logical = None
    if letter == "M1":
        logical = mixed_logical_counts(active, operations)
    else:
        expected_total = operations + counts.get("UPDATE", 0) if letter == "F" else operations
        require(total == expected_total, "workload total (transaction vs call accounting)")
    for op, proportion in MIX[letter].items():
        n = counts.get(op, 0)
        if proportion == 1:
            require(n == operations, "exact " + op + " count")
        else:
            require(abs(n - proportion * operations) <= .01 * operations, "wrong " + op + " mix")

    def one(prefix):
        require(len(tagged[prefix]) == 1, "missing/duplicate " + prefix)
        return fields(tagged[prefix][0])

    def all_zero(prefix, keys):
        require(tagged[prefix], "missing " + prefix)
        for line in tagged[prefix]:
            f = fields(line)
            require(all(f.get(k) == "0" for k in keys), "error/missing counter in " + prefix)

    if engine == "axiom":
        cfg = one("AXIOM_CONFIG ")
        # Archived controls predate this field; missing means the original
        # singleton format only. An opt-in candidate must positively prove it.
        require(cfg.get("rolling_bottom", "0") == str(int(rolling_bottom)),
                "Axiom rolling-bottom mode")
        for key, value in {"storage_backend": "raw", "storage_path": "/dev/nvme2n1",
                           "memtable_pipeline_budget_bytes": str(memtable_pipeline_budget_bytes), "trl_governor_fpr": target_fpr,
                           "wal": "enabled" if wal_enabled else "disabled"}.items():
            require(cfg.get(key) == value, "Axiom config " + key)
        if memtable_bytes_per_shard is not None:
            require(cfg.get("memtable_bytes_per_shard") == str(memtable_bytes_per_shard),
                    "Axiom config memtable_bytes_per_shard")
        pc = one("[config] page_cache_bytes=")
        require(all(pc.get(k) == v for k, v in {"page_cache_bytes": "65536", "slots": "16", "enabled": "1"}.items()), "page cache construction")
        cache = one("[axiom-cache] phase=foreground ")
        if cache_share_pipeline:
            from verify_full_cache import check_foreground
            check_foreground(cache, memtable_pipeline_budget_bytes)
        else:
            require(cache.get("budget_mb") == "0" and cache.get("slots") == "16", "cache capacity")
            require(cache.get("resident", "").isdigit() and 0 <= int(cache["resident"]) <= 16, "cache residents")
        # Scan paths need not access the point-read cache. Zero E hits is valid.
        require(cache.get("hits", "").isdigit(), "cache hit counter")
        all_zero("[axiom-ycsb-read-failures]", ("not_found", "get_error", "decode_error"))
        all_zero("[axiom-wal-sync]", ("errors",))
        if wal_enabled:
            pipe = one("[axiom-wal-write-pipeline]")
            require(pipe.get("errors") == "0" and int(pipe["submitted_blocks"]) > 0 and pipe["submitted_blocks"] == pipe.get("completed_blocks"), "WAL drain/errors")
            require(2 <= int(pipe["peak_active_writers"]) <= 4 and pipe.get("peak_buffer_bytes") == "327680" and int(pipe["live_buffer_bytes"]) <= 327680, "WAL concurrency/buffer bound")
        else:
            # The binding emits pipeline totals only for submitted WAL blocks
            # or errors. Off must have neither, including during cleanup.
            require(not tagged["[axiom-wal-write-pipeline]"], "WAL activity in WAL-off run")
            all_zero("[axiom-wal-sync]", ("requests", "completions", "busy_skips", "errors", "busy"))
        pool = one("[axiom-storage] phase=settled ")
        require(pool.get("capacity_bytes") == "2199023255552", "raw pool capacity")
        scan = one("[axiom-scan] phase=foreground ")
        require(all(scan.get(k) == "0" for k in ("scan_errors", "db_errors", "decode_errors")), "scan errors")
        require(int(scan["adapter_scans"]) == counts.get("SCAN", 0), "scan count")
    else:
        if not wal_enabled or tagged["ROCKS_WAL "]:
            require(tagged["ROCKS_WAL "] ==
                    [f"ROCKS_WAL enabled={int(wal_enabled)} sync=0"], "effective native Rocks WAL policy")
        require(tagged["ROCKS_CONFIG "] == [ROCKS_CONFIG], "qualified Rocks configuration")
        require(tagged["ROCKS_MICROCACHE "] == [ROCKS_CACHE], "qualified Rocks cache")
        memory = [fields(line) for line in tagged["ROCKS_MEMORY "]]
        require(collections.Counter(f.get("phase") for f in memory) == {"open": 1, "cleanup_begin": 1}, "Rocks memory phases")
        for f in memory:
            require(f.get("block_cache_capacity_bytes") == "65536", "Rocks cache capacity")
            require(all(f.get(k, "").isdigit() for k in ("block_cache_bytes", "block_cache_pinned_bytes", "table_readers_bytes", "memtables_bytes")), "Rocks memory counters")
            require(int(f["block_cache_pinned_bytes"]) <= int(f["block_cache_bytes"]), "Rocks pinned accounting")
        all_zero("ROCKS_STATE ", ("background_errors",))
        waited = tagged["[rocksdb] WaitForCompact(flush=true,close_db=true)"]
        require(len(waited) == 1 and waited[0].endswith("status=OK"), "Rocks cleanup did not drain")
    return {"engine": engine, "workload": letter, "records": records, "transactions": operations,
            "cache_capacity_bytes": 65536 + (int(cache["elastic_bytes"]) if cache_share_pipeline else 0),
            "cache_obligatory_floor_bytes": 65536, "cache_share_pipeline": cache_share_pipeline, "wal_enabled": wal_enabled,
            "axiom_target_fpr": target_fpr if engine == "axiom" else None,
            "axiom_rolling_bottom": rolling_bottom if engine == "axiom" else None,
            "metrics": metrics, "workload_calls": counts, "mixed_logical_counts": logical,
            "final_workload_histogram": heartbeat, "validation": "PASS"}

def check_telemetry(result):
    status = dict(line.rstrip("\n").split("=", 1) for line in (result / "tracked-service.status").read_text().splitlines() if "=" in line)
    require((result / "cpu-io-sampler.log").stat().st_size == 0, "CPU/I/O sampler error")
    with (result / "cpu-io-samples.tsv").open() as stream:
        rows = (line.rstrip("\n").split("\t") for line in stream if not line.startswith("#"))
        header = next(rows)
        require(len(header) == 31, "CPU/I/O schema")
        first = last = None
        n = 0
        for row in rows:
            require(len(row) == len(header), "ragged telemetry")
            stamp = int(row[1])
            require(row[4] == status["ycsb_pid"] and row[5] == status["ycsb_start_ticks"], "telemetry PID identity")
            require(last is None or stamp > last, "nonmonotonic telemetry")
            first = stamp if first is None else first
            last = stamp
            n += 1
        require(n > 2, "empty telemetry")
        require(abs(first - int(status["cpu_io_begin_us"])) < 5000000 and abs(int(status["cpu_io_end_us"]) - last) < 5000000, "telemetry boundary gap")
    time_log = (result / "time.log").read_text()
    require(re.findall(r"^\s*Exit status: (\d+)$", time_log, re.M) == ["0"], "process exit status")
    resources = {}
    for label in ("User time (seconds)", "System time (seconds)", "Maximum resident set size (kbytes)", "Minor (reclaiming a frame) page faults", "Major (requiring I/O) page faults"):
        m = re.search(r"^\s*" + re.escape(label) + r": ([0-9.]+)$", time_log, re.M)
        require(m is not None, "missing time metric " + label)
        resources[label] = float(m[1])
    return resources

class Gates(unittest.TestCase):
    def test_mixed_reconstruction_and_mutations(self):
        counts = dict(READ=600000, UPDATE=300000, INSERT=100000, SCAN=100000)
        logical = mixed_logical_counts(counts, 1000000)
        self.assertEqual(logical, dict(READ=500000, UPDATE=200000, INSERT=100000,
                                      SCAN=100000, READMODIFYWRITE=100000))
        for bad in (dict(counts, READ=500000), dict(counts, UPDATE=200000),
                    dict(counts, SCAN=0), dict(counts, DELETE=1),
                    dict(counts, READ=-1), dict(counts, READ=600000.0)):
            with self.assertRaises(ValueError):
                mixed_logical_counts(bad, 1000000)
        for wrong in (1100000, 900000, 0):
            with self.assertRaises(ValueError):
                mixed_logical_counts(counts, wrong)

    def fixture(self, engine, letter):
        records, ops = 5000000000, 1000000000
        counts = MIX[letter]
        blocks = " ".join(f"[{op}: Count={int(p*ops)} Avg=1 99=2]" for op, p in counts.items())
        total = sum(int(p*ops) for p in counts.values())
        lines = ["Load threads: 16", f"1 sec: {records} operations; [INSERT: Count={records} Avg=1]", "Load runtime(sec): 1000", f"Load operations(ops): {records}", "Load throughput(ops/sec): 5000000", "Run threads: 96", f"1 sec: {total} operations; {blocks}", "Run runtime(sec): 1000", f"Run operations(ops): {ops}", "Run throughput(ops/sec): 1000000", "Run cleanup(sec): 1"]
        if engine == "axiom":
            lines += ["AXIOM_CONFIG storage_backend=raw storage_path=/dev/nvme2n1 memtable_pipeline_budget_bytes=637534208 trl_governor_fpr=0.05 wal=enabled", "[config] page_cache_bytes=65536 slots=16 enabled=1", "[axiom-cache] phase=foreground budget_mb=0 slots=16 resident=16 hits=0", "[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0", "[axiom-wal-sync] errors=0", "[axiom-wal-write-pipeline] errors=0 submitted_blocks=100 completed_blocks=100 peak_active_writers=4 peak_buffer_bytes=327680 live_buffer_bytes=327680", "[axiom-storage] phase=settled capacity_bytes=2199023255552", f"[axiom-scan] phase=foreground scan_errors=0 db_errors=0 decode_errors=0 adapter_scans={int(counts.get('SCAN', 0)*ops)}"]
        else:
            lines += [ROCKS_CONFIG, ROCKS_CACHE, "ROCKS_STATE background_errors=0", "[rocksdb] WaitForCompact(flush=true,close_db=true) status=OK"]
            lines += [f"ROCKS_MEMORY phase={p} block_cache_capacity_bytes=65536 block_cache_bytes=100000 block_cache_pinned_bytes=50000 table_readers_bytes=400000000 memtables_bytes=100000" for p in ("open", "cleanup_begin")]
        return "\n".join(lines)

    def test_all_arms_and_failure_mutations(self):
        for engine in ("axiom", "rocks"):
            for letter in MIX:
                text = self.fixture(engine, letter)
                check_log(text.splitlines(), engine, letter, 5000000000, 1000000000)
                for old, new in (("Run operations(ops): 1000000000", "Run operations(ops): 999999999"), ("Load threads: 16", "Load threads: 96"), ("Run threads: 96", "Run threads: 16"), ("Run cleanup(sec): 1", "Run cleanup(sec): nan"), ("[INSERT: Count=5000000000", "[INSERT: Count=4999999999"), ("Run runtime(sec): 1000", "Run runtime(sec): 1200")):
                    with self.assertRaises(ValueError):
                        check_log(text.replace(old, new).splitlines(), engine, letter, 5000000000, 1000000000)
                for op in ("READ", "UPDATE", "INSERT", "SCAN"):
                    with self.assertRaises(ValueError):
                        check_log((text + f"\n[{op}_FAILED: Count=1 Avg=0]").splitlines(), engine, letter, 5000000000, 1000000000)
                for old, new in (("slots=16", "slots=0"), ("not_found=0", "not_found=1"), ("scan_errors=0", "scan_errors=1"), ("completed_blocks=100", "completed_blocks=99")) if engine == "axiom" else (("capacity_bytes=65536", "capacity_bytes=0"), ("background_errors=0", "background_errors=1"), ("status=OK", "status=IOError")):
                    with self.assertRaises(ValueError):
                        check_log(text.replace(old, new).splitlines(), engine, letter, 5000000000, 1000000000)

    def test_wal_off_is_separate_and_verified(self):
        for engine in ("axiom", "rocks"):
            text = self.fixture(engine, "A")
            if engine == "axiom":
                text = '\n'.join(line for line in text.splitlines()
                                 if not line.startswith('[axiom-wal-write-pipeline]'))
                text = text.replace('wal=enabled', 'wal=disabled').replace(
                    '[axiom-wal-sync] errors=0',
                    '[axiom-wal-sync] requests=0 completions=0 busy_skips=0 errors=0 busy=0')
            else:
                text += '\nROCKS_WAL enabled=0 sync=0'
            report = check_log(text.splitlines(), engine, 'A', 5000000000, 1000000000,
                               wal_enabled=False)
            self.assertFalse(report['wal_enabled'])
            with self.assertRaises(ValueError):
                check_log(text.splitlines(), engine, 'A', 5000000000, 1000000000)
            with self.assertRaises(ValueError):
                check_log(self.fixture(engine, 'A').splitlines(), engine, 'A',
                          5000000000, 1000000000, wal_enabled=False)
            bad = text + ('\n[axiom-wal-write-pipeline] submitted_blocks=1 errors=0'
                          if engine == 'axiom' else '\nROCKS_WAL enabled=1 sync=0')
            with self.assertRaises(ValueError):
                check_log(bad.splitlines(), engine, 'A', 5000000000, 1000000000,
                          wal_enabled=False)

    def test_rolling_bottom_requires_explicit_expectation(self):
        original = self.fixture('axiom', 'A')
        candidate = original.replace('AXIOM_CONFIG ', 'AXIOM_CONFIG rolling_bottom=1 ')
        check_log(candidate.splitlines(), 'axiom', 'A', 5000000000, 1000000000,
                  rolling_bottom=True)
        with self.assertRaises(ValueError):
            check_log(candidate.splitlines(), 'axiom', 'A', 5000000000, 1000000000)
        for text in (original, candidate.replace('rolling_bottom=1', 'rolling_bottom=0'),
                     candidate.replace('rolling_bottom=1', 'rolling_bottom=true')):
            with self.assertRaises(ValueError):
                check_log(text.splitlines(), 'axiom', 'A', 5000000000, 1000000000,
                          rolling_bottom=True)

    def test_memtable_candidate_requires_exact_explicit_expectations(self):
        text = self.fixture('axiom', 'A').replace(
            'memtable_pipeline_budget_bytes=637534208',
            'memtable_pipeline_budget_bytes=5100273664 memtable_bytes_per_shard=95682560')
        expected = dict(memtable_pipeline_budget_bytes=5100273664,
                        memtable_bytes_per_shard=95682560)
        check_log(text.splitlines(), 'axiom', 'A', 5000000000, 1000000000, **expected)
        with self.assertRaises(ValueError):
            check_log(text.splitlines(), 'axiom', 'A', 5000000000, 1000000000)
        for old, new in (('5100273664', '637534208'), ('95682560', '11960320'),
                         ('memtable_bytes_per_shard=95682560', ''),
                         ('slots=16', 'slots=32'), ('not_found=0', 'not_found=1')):
            with self.assertRaises(ValueError):
                check_log(text.replace(old, new).splitlines(), 'axiom', 'A',
                          5000000000, 1000000000, **expected)

if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        unittest.main(argv=[sys.argv[0]])
    else:
        parser = argparse.ArgumentParser()
        parser.add_argument("engine", choices=("axiom", "rocks"))
        parser.add_argument("letter", choices=tuple(MIX))
        parser.add_argument("operations", type=int)
        parser.add_argument("log", type=pathlib.Path)
        parser.add_argument("--records", type=int, default=5000000000)
        parser.add_argument("--telemetry", action="store_true")
        parser.add_argument("--wal-disabled", action="store_true")
        parser.add_argument("--axiom-memtable-bytes", type=int)
        parser.add_argument("--axiom-rolling-bottom", action="store_true")
        parser.add_argument("--axiom-memtable-pipeline-budget-bytes", type=int,
                            default=637534208)
        parser.add_argument("--axiom-target-fpr", choices=("0.05", "0.025", "0.0125"), default="0.05")
        parser.add_argument("--axiom-cache-share-pipeline", action="store_true")
        args = parser.parse_args()
        try:
            with args.log.open() as stream:
                report = check_log(stream, args.engine, args.letter, args.records, args.operations,
                                   wal_enabled=not args.wal_disabled,
                                   memtable_pipeline_budget_bytes=args.axiom_memtable_pipeline_budget_bytes,
                                   memtable_bytes_per_shard=args.axiom_memtable_bytes,
                                   rolling_bottom=args.axiom_rolling_bottom, target_fpr=args.axiom_target_fpr, cache_share_pipeline=args.axiom_cache_share_pipeline)
            if args.telemetry:
                report["whole_process_resources"] = check_telemetry(args.log.parent)
            print(json.dumps(report, indent=2))
        except (ValueError, KeyError, OSError, StopIteration) as exc:
            print("FAIL: " + str(exc), file=sys.stderr)
            sys.exit(1)
