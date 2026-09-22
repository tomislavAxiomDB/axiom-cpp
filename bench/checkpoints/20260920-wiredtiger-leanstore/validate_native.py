#!/usr/bin/env python3
"""Read-only log gates for the unchanged harness and new native bindings.

This is a log sub-gate, not proof of a successful build, process exit, memory
calibration or benchmark campaign. Those require their separate evidence.
"""
import collections
import math
import re

MIX = {"A": {"READ": .5, "UPDATE": .5}, "B": {"READ": .95, "UPDATE": .05},
       "C": {"READ": 1.}, "D": {"READ": .95, "INSERT": .05},
       "E": {"SCAN": .95, "INSERT": .05}, "F": {"READ": 1., "UPDATE": .5}}
OPERATIONS = {w: (500_000_000 if w == "C" else 200_000_000 if w == "E"
                  else 1_000_000_000) for w in MIX}
PREFIXES = {"wiredtiger": ("db config: ", "table config: "),
            "leanstore": ("LEANSTORE_CONFIG ",)}
ALL_CONFIG_PREFIXES = tuple(prefix for prefixes in PREFIXES.values() for prefix in prefixes)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_plan(plan):
    require(plan.get("engine") in PREFIXES, "unknown native engine")
    require(plan.get("workload") in MIX, "unknown workload")
    require(plan.get("kind") in ("qualification", "calibration", "scored_5b"),
            "explicit result scope is required")
    wal_enabled = plan.get("wal_enabled")
    require(type(wal_enabled) is bool, "explicit boolean WAL policy required")
    require(wal_enabled or (plan["engine"] == "wiredtiger" and plan["kind"] == "calibration"),
            "WAL-disabled result cannot enter the logged scored campaign")
    require(plan.get("durability_profile") == ("LOGGED_ASYNC_COMMIT" if wal_enabled
            else "WAL_DISABLED_CHECKPOINT_ONLY"), "durability label mismatch")
    for name in ("records", "transactions"):
        require(type(plan.get(name)) is int and plan[name] > 0, "invalid " + name)
    loads = (16, 96) if plan["engine"] == "wiredtiger" else (96,)
    require(type(plan.get("load_clients")) is int and plan["load_clients"] in loads
            and plan.get("run_clients") == 96,
            "native client profile mismatch")
    if plan["kind"] == "scored_5b":
        require(plan["records"] == 5_000_000_000 and
                plan["transactions"] == OPERATIONS[plan["workload"]],
                "scored campaign operation counts changed")
    prefixes = PREFIXES[plan["engine"]]
    config = plan.get("expected_config_lines")
    require(isinstance(config, list) and len(config) == len(prefixes) and
            all(isinstance(line, str) and line.startswith(prefix) and
                len(line) > len(prefix) and "\n" not in line
                for prefix, line in zip(prefixes, config)),
            "freeze complete expected native configurations before execution")


def check_log(lines, plan):
    check_plan(plan)
    scalars = collections.defaultdict(list)
    configs, lean_final, final, order = [], [], {}, []
    running = False
    fatal = (r"FATAL:|terminate called|Assertion .*failed|Segmentation fault|"
             r"AddressSanitizer|runtime error:|Database (?:configuration|phase transition) failed|"
             r"No space left on device|WT_PANIC|WT_ERROR")
    for raw in lines:
        line = raw.rstrip("\n")
        require(not re.search(fatal, line), "fatal diagnostic")
        if line.startswith("Run threads:"):
            running = True
            order.append("run")
        metric = re.fullmatch(r"((?:Load|Run) (?:threads|runtime\(sec\)|operations\(ops\)|"
                              r"throughput\(ops/sec\)|cleanup\(sec\))|"
                              r"Load-to-run transition\(sec\)): (\S+)", line)
        if metric:
            scalars[metric[1]].append(metric[2])
            if metric[1] == "Load throughput(ops/sec)":
                order.append("loaded")
            elif metric[1] == "Load-to-run transition(sec)":
                order.append("transition")
        if line.startswith(ALL_CONFIG_PREFIXES):
            configs.append(line)
        if line.startswith("LEANSTORE_FINAL "):
            lean_final.append(line)
        blocks = re.findall(r"\[([A-Z_-]+): Count=([0-9]+)([^\]]*)\]", line)
        for op, count, _ in blocks:
            require(not op.endswith(("_FAILED", "-FAILED")) or int(count) == 0,
                    "failed operation " + op)
        beat = re.search(r"([0-9]+) operations;", line)
        if beat:
            counts = {op: int(count) for op, count, _ in blocks}
            require(len(counts) == len(blocks) and sum(counts.values()) == int(beat[1]),
                    "heartbeat/histogram mismatch")
            final["run" if running else "load"] = (int(beat[1]), counts, line)

    def number(name, positive=False):
        require(len(scalars[name]) == 1, "missing/duplicate " + name)
        value = float(scalars[name][0])
        require(math.isfinite(value) and (value > 0 if positive else value >= 0),
                "invalid " + name)
        return value

    metrics = {}
    for phase, count, clients in (("Load", plan["records"], plan["load_clients"]),
                                   ("Run", plan["transactions"], plan["run_clients"])):
        for key in ("threads", "operations(ops)", "runtime(sec)", "throughput(ops/sec)"):
            metrics[phase + " " + key] = number(phase + " " + key, positive=True)
        require(metrics[phase + " threads"] == clients, "client count " + phase)
        require(metrics[phase + " operations(ops)"] == count, "operation count " + phase)
        require(abs(metrics[phase + " runtime(sec)"] *
                    metrics[phase + " throughput(ops/sec)"] / count - 1) < .0001,
                "throughput arithmetic " + phase)
    for name in ("Run cleanup(sec)", "Load-to-run transition(sec)"):
        metrics[name] = number(name)
    require(not scalars["Load cleanup(sec)"], "unexpected load-only cleanup")
    require(order == ["loaded", "transition", "run"], "phase ordering")
    require(configs == plan["expected_config_lines"], "native configuration mismatch")
    require(set(final) == {"load", "run"}, "missing final heartbeat")
    require(final["load"][0] == plan["records"] and
            final["load"][1].get("INSERT") == plan["records"] and
            all(n == 0 for op, n in final["load"][1].items() if op != "INSERT"),
            "load insert counts")
    total, counts, heartbeat = final["run"]
    letter, transactions = plan["workload"], plan["transactions"]
    require({op for op, n in counts.items() if n} == set(MIX[letter]), "operation types")
    require(total == transactions + (counts.get("UPDATE", 0) if letter == "F" else 0),
            "transaction versus engine-call count")
    for op, fraction in MIX[letter].items():
        count = counts.get(op, 0)
        require(count == transactions if fraction == 1 else
                abs(count - fraction * transactions) <= .01 * transactions,
                "operation mix " + op)
    native_final = None
    if plan["engine"] == "leanstore":
        require(len(lean_final) == 1, "missing/duplicate native drain result")
        native_final = dict(re.findall(r"([a-z_]+)=([^\s]+)", lean_final[0]))
        require(set(native_final) == {"data_gib", "allocated_gib", "wal_gib", "drained"}
                and native_final["drained"] == "true", "native drain incomplete")
        for name in ("data_gib", "allocated_gib", "wal_gib"):
            value = float(native_final[name])
            require(math.isfinite(value) and value > 0, "invalid native storage metric")
            native_final[name] = value
        require(native_final["allocated_gib"] >= native_final["data_gib"],
                "native data exceeds allocated storage")
    else:
        require(not lean_final, "mixed engine output")
    metrics["End-to-end phases(sec)"] = sum(metrics[name] for name in (
        "Load runtime(sec)", "Load-to-run transition(sec)",
        "Run runtime(sec)", "Run cleanup(sec)"))
    return {"log_validation": "PASS", "kind": plan["kind"], "engine": plan["engine"],
            "wal_enabled": plan["wal_enabled"], "durability_profile": plan["durability_profile"],
            "workload": letter, "records": plan["records"], "transactions": transactions,
            "metrics": metrics, "engine_config": configs, "native_final": native_final,
            "workload_calls": counts, "final_workload_histogram": heartbeat}
