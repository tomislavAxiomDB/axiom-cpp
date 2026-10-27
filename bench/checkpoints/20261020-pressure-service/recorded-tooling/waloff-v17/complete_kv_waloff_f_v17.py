#!/usr/bin/env python3
"""Complete the requested F run, validate normal close/reopen, preserve evidence."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tarfile
import time

ROOT = Path(__file__).resolve().parent
prep = json.loads((ROOT / "preparation-waloff-f-v17.json").read_text())
packet = Path(prep["kv"]["result_dir"])
state = dict(state="WAITING_FOR_F", pid=os.getpid(), packet=str(packet),
             unit=prep["kv"]["unit"], stages={}, stop_authorization=None)


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def save():
    (ROOT / "completion-kv-waloff-f-v17.json").write_text(json.dumps(state, indent=2) + "\n")


def run(name, argv):
    item = dict(argv=list(map(str, argv)), started_utc=utc())
    state.update(current=name)
    state["stages"][name] = item
    save()
    with (ROOT / ("completion-kv-waloff-f-v17-" + name + ".log")).open("w") as log:
        process = subprocess.Popen(item["argv"], stdout=log, stderr=subprocess.STDOUT)
        item["pid"] = process.pid
        save()
        item["returncode"] = process.wait()
    item["finished_utc"] = utc()
    save()
    assert item["returncode"] == 0, name


save()
try:
    while True:
        status = dict(line.split("=", 1) for line in
                      (packet / "tracked-service.status").read_text().splitlines() if "=" in line)
        assert status["unit"] == prep["kv"]["unit"]
        assert status["state"] != "FAILED", status
        if status["state"] == "EXITED":
            assert status["exit"] == "0" and status["fatal_lines"] == "0", status
            break
        time.sleep(2)
    while subprocess.check_output(["systemctl", "--user", "show", status["unit"],
                                   "-p", "ActiveState", "--value"], text=True).strip() != "inactive":
        time.sleep(2)
    state["state"] = "VALIDATING_F"
    save()
    manifest = json.loads((ROOT / "source-v17-manifest.json").read_text())
    for name, digest in manifest["files"].items():
        assert hashlib.sha256((ROOT / "source-v17" / name).read_bytes()).hexdigest() == digest, name
    for name, target in manifest["symlinks"].items():
        assert os.readlink(ROOT / "source-v17" / name) == target, name
    build = json.loads((ROOT / "benchmark-build-v17.json").read_text())
    assert hashlib.sha256((packet / "ycsb").read_bytes()).hexdigest() == \
        build["binaries"][str(ROOT / "ycsb-v17/ycsb")]
    for name, digest in prep["tool_hashes"].items():
        assert hashlib.sha256((ROOT / name).read_bytes()).hexdigest() == digest, name
    metrics = json.loads(subprocess.check_output(
        ["python3", "-B", ROOT / "summarize_results.py", "kv", packet], text=True))
    assert metrics["exit_status"] == 0 and not metrics["errors"]
    assert metrics["phases"]["load"]["operations"] == 1000000000
    assert metrics["phases"]["run"]["operations"] == 1000000000
    text = (packet / "run.log").read_text()
    failures = re.findall(
        r"\[axiom-ycsb-read-failures\] not_found=(\d+) get_error=(\d+) decode_error=(\d+)", text)
    assert failures and all(row == ("0", "0", "0") for row in failures), failures
    final = metrics["final_latency_line"]
    counts = dict((name, int(count)) for name, count in
                  re.findall(r"\[(READ|UPDATE|INSERT|SCAN|READ-MODIFY-WRITE): Count=(\d+)", final))
    assert set(counts) == {"READ", "UPDATE"}, counts
    assert counts["READ"] == 1000000000 and 0 < counts["UPDATE"] < counts["READ"], counts
    metrics["logical_operation_counts"] = {"READ": counts["READ"] - counts["UPDATE"], "READ-MODIFY-WRITE": counts["UPDATE"]}
    metrics["latency_scope"] = "Underlying Read and Update calls; this frozen harness has no end-to-end RMW latency histogram."
    failed_counts = re.findall(r"\[([A-Z-]+(?:-|_)FAILED): Count=(\d+)", text)
    assert all(int(count) == 0 for _, count in failed_counts), failed_counts
    assert metrics["axiom-wal-sync"]["errors"] == "0"
    assert all(metrics["axiom-scan"][key] == "0" for key in ("scan_errors", "db_errors", "decode_errors"))
    import waloff_v17_common
    metrics['sharing_validation'] = waloff_v17_common.validate_runtime('f', packet, metrics)
    metrics.update(workload="F", uncommitted_candidate=True, operation_counts=counts, read_failures=failures,
                   commit=prep["commit"], source_manifest_sha256=
                   hashlib.sha256((ROOT / "source-v17-manifest.json").read_bytes()).hexdigest())
    (ROOT / "kv-waloff-f-v17-summary.json").write_text(json.dumps(metrics, indent=2) + "\n")
    run("reopen", ["python3", "-B", ROOT / "reopen_kv_waloff_f_v17.py"])
    assert json.loads((ROOT / "kv-waloff-f-v17-reopen/status.json").read_text())["state"] == "PASS"
    state["state"] = "PRESERVING_F"
    save()
    with open("/mnt/nvme1/.axiom-benchmark.lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        run("catalog", ["sudo", "-n", "python3", "-B", ROOT / "preserve_completed_kv_waloff_f_v17.py"])
        catalog = json.loads((ROOT / "kv-waloff-f-v17-pool-evidence/receipt.json").read_text())["catalog_sha256"]
        archive = Path("/home/ubuntu/axiom-pressure-service-results.20261020/kv-waloff-f-v17-completed.tar.gz")
        assert not archive.exists()
        inputs = [str(packet.relative_to(ROOT)), "kv-waloff-f-v17-summary.json", "kv-waloff-f-v17-reopen",
                  "kv-waloff-f-v17-pool-evidence", "source-v17-manifest.json", "source-v17.patch",
                  "preparation-waloff-f-v17.json", "benchmark-build-v17.json", "validation-v17.json",
                  "complete_kv_waloff_f_v17.py", "monitor_kv_waloff_f_v17.py", "summarize_results.py",
                  "preflight-constructor.gdb", "preflight-waloff-constructor-v17.gdb", "whole_pool_image.py", "kv/storage_pool_ycsb.properties",
                  *prep["tool_hashes"]]
        hashes = {}
        with tarfile.open(archive, "w:gz", compresslevel=1) as tar:
            for name in inputs:
                tar.add(ROOT / name, arcname=name)
        with tarfile.open(archive, "r:gz") as tar:
            for member in tar:
                if member.isfile():
                    expected = hashlib.sha256((ROOT / member.name).read_bytes()).hexdigest()
                    assert hashlib.sha256(tar.extractfile(member).read()).hexdigest() == expected
                    hashes[member.name] = expected
        receipt = dict(state="VERIFIED", archive=str(archive), bytes=archive.stat().st_size,
                       sha256=hashlib.sha256(archive.read_bytes()).hexdigest(),
                       verified_files=len(hashes), files=hashes, catalog_sha256=catalog,
                       finished_utc=utc(), note="WAL-off run of v17 with validated compaction ownership fix and sharing retained, normal F completion and reopen PASS; same scale and settings as retained F except WAL disabled; compaction ownership fix also differs from retained v16 control. Sharing remains enabled.")
        (ROOT / "kv-waloff-f-v17-archive.json").write_text(json.dumps(receipt, indent=2) + "\n")
        (archive.parent / "kv-waloff-f-v17-archive.json").write_text(json.dumps(receipt, indent=2) + "\n")
    state.update(state="F_VALIDATED_AND_ARCHIVED", finished_utc=utc(), archive=receipt["archive"])
    save()
    print(json.dumps(state, indent=2), flush=True)
except BaseException as error:
    state.update(state="FAILED", error=repr(error), finished_utc=utc())
    save()
    raise
