#!/usr/bin/env python3
"""Assess completed A, preserving differences from the historical reference."""
import datetime
import hashlib
import json
from pathlib import Path
import re
import shutil

root = Path(__file__).resolve().parent
packet = Path(json.loads((root / "preparation-a-v12.json").read_text())["kv"]["result_dir"])
old = Path("/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/runs/axiom-A.vr2ub1Qg")
current = json.loads((root / "kv-a-v12-summary.json").read_text())
baseline = json.loads((old / "summary.json").read_text())
assert json.loads((root / "completion-kv-a-v12.json").read_text())["state"] == "A_VALIDATED_AND_ARCHIVED"
assert json.loads((root / "kv-a-v12-reopen/status.json").read_text())["state"] == "PASS"
archive = json.loads((root / "kv-a-v12-archive.json").read_text())
assert hashlib.sha256(Path(archive["archive"]).read_bytes()).hexdigest() == archive["sha256"]


def tags(text, prefix):
    return [dict(re.findall(r"([\w-]+)=([^ ]+)", line)) for line in text.splitlines()
            if line.startswith(prefix)]


def latency(line, operation):
    part = re.search(r"\[" + operation + r": ([^\]]+)", line)[1]
    return {key: float(value) for key, value in re.findall(r"([0-9A-Za-z.]+)=([0-9.]+)", part)}


def read_metrics(path, seconds, logical_reads):
    text = (path / "run.log").read_text()
    row = tags(text, "[axiom-io-foreground] class=get-rd ")[-1]
    io_count, busy = int(row["ops"]), int(row["busy_ns"])
    scheduler = next(line for line in text.splitlines()
                     if line.startswith("[axiom-io-scheduler] phase=foreground "))
    wait = int(re.search(r"get-rd=\{[^}]*wait_ns:(\d+)", scheduler)[1])
    return dict(disk_reads=io_count, disk_reads_per_logical_read=io_count/logical_reads,
                disk_reads_s=io_count/seconds, mean_disk_read_us=busy/io_count/1000,
                disk_time_per_logical_read_us=busy/logical_reads/1000,
                scheduler_wait_seconds=wait/1e9,
                scheduler_wait_per_disk_read_us=wait/io_count/1000,
                scheduler_wait_per_logical_read_us=wait/logical_reads/1000,
                average_reads_in_io=busy/seconds/1e9,
                average_reads_waiting_for_scheduler=wait/seconds/1e9)


text = (packet / "run.log").read_text()
phase = current["phases"]["run"]
old_phase = baseline["metrics"]
new_io = read_metrics(packet, phase["seconds"], current["operation_counts"]["READ"])
old_io = read_metrics(old, old_phase["Run runtime(sec)"], baseline["workload_calls"]["READ"])
new_latency = {name: latency(current["final_latency_line"], name) for name in ("READ", "UPDATE")}
old_latency = {name: latency(baseline["final_workload_histogram"], name) for name in ("READ", "UPDATE")}
peak = tags(text, "[axiom-routing-segpeak-live]")[-1]
route = dict(peak_live_bytes_without_fences=int(peak["bytes_without_fences"]),
             peak_live_accounting_entries=int(peak["accounting_entries"]),
             peak_live_bpe_without_fences=8*int(peak["bytes_without_fences"])/int(peak["accounting_entries"]),
             peak_live_duplicates=int(peak["duplicate_entries"]), peak_live_migrating=int(peak["migrating"]),
             final=tags(text, "[axiom-routing-final]")[-1], measured_negative_query_fpr=None,
             note="Live routing peak is not settled routing. Normal close rolled back unfinished compaction and retained its durable inputs; the engine suppressed final routing/FPR metrics. The separate reopen/read-decode check passed.")
properties_equal = (old / "workload.properties").read_bytes() == (root / "kv/storage_pool_ycsb.properties").read_bytes()
assert properties_equal
def env(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines())
old_env, new_env = env(old / "environment.txt"), env(packet / "environment.txt")
# The new runner records AXIOM_* and MALLOC_ARENA_MAX only. Locale/timezone
# remain explicitly exported by the copied runner, outside that filtered file.
assert "export TZ=UTC LC_ALL=C" in (packet / "runner.sh").read_text()
new_env.update(TZ="UTC", LC_ALL="C")
env_diff = {key: dict(old=old_env.get(key), new=new_env.get(key))
            for key in old_env.keys() | new_env.keys() if old_env.get(key) != new_env.get(key)}
result = dict(
    state="A_COMPLETE_CORRECTNESS_CHECKS_PASS_SCHEDULER_DELAY_MEASURED",
    created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
    commit=current["commit"], packet=str(packet), historical_reference=str(old),
    current=current, historical_summary=baseline,
    throughput_change_percent=100*(phase["ops_s"]/old_phase["Run throughput(ops/sec)"]-1),
    run_plus_cleanup_seconds=phase["seconds"]+phase["cleanup_seconds"],
    historical_run_plus_cleanup_seconds=old_phase["Run runtime(sec)"]+old_phase["Run cleanup(sec)"],
    current_read_io=new_io, historical_read_io=old_io,
    current_latency_us=new_latency, historical_latency_us=old_latency,
    routing=route, properties_byte_identical=properties_equal, environment_difference=env_diff,
    comparisons=["Different engine revisions and fresh-load topology.",
                 "Current 1B loaded keys; historical 5B. Both execute 1B A operations.",
                 "Historical scheduler off; current pressure scheduling and flush exemption.",
                 "Historical routing and memory samplers ran at 250ms; current disabled.",
                 "Independent random streams. This is not an isolated scheduler experiment.",
                 "Current measurements include two 20s read-only /proc and existing-counter captures. No debugger attach, target suspension, configuration change, or added in-process instrumentation."],
    normal_interval=json.loads((packet / "wait-diagnostic-161452/analysis.json").read_text()),
    slow_interval=json.loads((packet / "wait-diagnostic-161726/analysis.json").read_text()),
    findings=[
        "Scheduler waiting is a measured added delay. Its 9.51us per logical read is close to the 9.62us increase in mean read latency; disk service time is nearly unchanged over the full run.",
        "During the slow compaction interval, about 24.6 callers waited before issuing reads, mostly for compaction reads to finish. About 65.3 point reads were concurrently in their I/O scopes.",
        "The compaction I/O worker was observed running or waiting for I/O/events, with no sampled futex wait. Client samples show scheduler condition waiting, with few waits for its mutex.",
        "This evidence does not establish a device capacity ceiling, prove all scheduling delay unnecessary, or measure the speedup from removing it.",
        "The committed candidate is unchanged. Broader performance work remains unresolved; this run and diagnosis do not declare that objective complete."
    ],
    next_discriminating_question="Can foreground reads proceed during the measured delay without delaying the compaction reads/writes they currently wait for? Preserve required compaction progress, memory limits, and both existing KV/TX results.",
    archive={key: archive[key] for key in ("archive", "sha256", "bytes", "verified_files", "catalog_sha256")}
)
(root / "assessment-kv-a-v12.json").write_text(json.dumps(result, indent=2) + "\n")
persistent = Path("/home/ubuntu/axiom-pressure-service-results.20261020")
shutil.copy2(root / "assessment-kv-a-v12.json", persistent / "assessment-kv-a-v12.json")
shutil.copy2(Path(__file__), persistent / Path(__file__).name)
print(json.dumps({key: result[key] for key in ("throughput_change_percent", "current_read_io",
      "historical_read_io", "routing", "environment_difference", "archive")}, indent=2))
