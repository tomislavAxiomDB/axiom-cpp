#!/usr/bin/env python3
"""Corrected-build recovery of retained D database after the original v16 shutdown deadlocked. Original failure is preserved."""
import datetime
import fcntl
import hashlib
import json
import os
import pathlib
import re
import shlex
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent
PACKET = pathlib.Path(json.loads((ROOT / "preparation-waloff-d-v16.json").read_text())["kv"]["result_dir"])
OUT = ROOT / "kv-waloff-d-v17-recovery"
RAW = "/dev/nvme2n1"


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def save():
    (OUT / "status.json").write_text(json.dumps(state, indent=2) + "\n")


with open("/mnt/nvme1/.axiom-benchmark.lock", "a") as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    status = dict(line.split("=", 1) for line in
                  (PACKET / "tracked-service.status").read_text().splitlines() if "=" in line)
    assert status["state"] == "EXITED" and status["exit"] == "0"
    active = subprocess.check_output(
        ["systemctl", "--user", "show", status["unit"], "-p", "ActiveState", "--value"],
        text=True).strip()
    assert active == "inactive", active
    assert subprocess.run(["sudo", "-n", "fuser", RAW],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 1
    assert subprocess.check_output(["stat", "-c", "%U:%G %a", RAW], text=True).strip() == "root:disk 660"
    assert json.loads((ROOT / "kv-waloff-d-v16-reopen/status.json").read_text())["state"] == "FAILED"
    assert json.loads((ROOT / "waloff-v16-status.json").read_text())["state"] == "FAILED"
    assert json.loads((ROOT / "kv-waloff-d-v16-failed-pool-evidence/receipt.json").read_text())["state"] == "PRESERVED"
    assert json.loads((ROOT / "validation-v17.json").read_text())["state"] == "PASS"
    for check, expected_state in [("baseline-v2", "REPRODUCED"), ("candidate-v2", "PASS"), ("candidate-asan-v2", "PASS")]:
        assert json.loads((ROOT / "journal-handoff-regression" / (check + "-status.json")).read_text())["state"] == expected_state
    build = json.loads((ROOT / "benchmark-build-v17.json").read_text())
    assert build["state"] == "PASS"
    assert hashlib.sha256((ROOT / "source-v17-manifest.json").read_bytes()).hexdigest() == build["source_manifest_sha256"]
    binary = ROOT / "ycsb-v17/ycsb"
    assert hashlib.sha256(binary.read_bytes()).hexdigest() == build["binaries"][str(ROOT / "ycsb-v17/ycsb")]
    OUT.mkdir(exist_ok=False)
    state = dict(state="PREFLIGHT", started_utc=utc(), pid=os.getpid(),
                 purpose="10000 known-loaded key read/decode checks and normal shutdown after recovery from original failed v16 reopen; no throughput comparison")
    save()
    argv = shlex.split((PACKET / "command.txt").read_text())
    argv[0] = str(binary)
    argv.remove("-load")
    changes = {"operationcount": "10000", "readproportion": "1",
               "scanproportion": "0", "insertproportion": "0", "updateproportion": "0", "readmodifywriteproportion": "0", "requestdistribution": "uniform"}
    for i, value in enumerate(argv):
        key, sep, _ = value.partition("=")
        if sep and key in changes:
            argv[i] = key + "=" + changes[key]
    original = json.loads((ROOT / "kv-waloff-d-v16-reopen/status.json").read_text())
    assert argv[1:] == original["argv"][1:], "recovery arguments differ"
    state.update(binary_sha256=build["binaries"][str(binary)], source_manifest_sha256=build["source_manifest_sha256"], original_failed_status=str(ROOT / "kv-waloff-d-v16-reopen/status.json"))
    env = dict(os.environ, TZ="UTC", LC_ALL="C")
    for key in list(env):
        if key.startswith("AXIOM_") or key in ("LD_PRELOAD", "MALLOC_CONF", "MALLOC_ARENA_MAX"):
            del env[key]
    env.update(dict(line.split("=", 1) for line in (PACKET / "environment.txt").read_text().splitlines()))
    state.update(argv=argv, environment={k: v for k, v in env.items()
                                      if k.startswith("AXIOM_") or k == "MALLOC_ARENA_MAX"})
    assert state["environment"] == original["environment"]
    save()
    with (OUT / "preflight.log").open("w") as log:
        checked = subprocess.run(["gdb", "--batch", "--nx", "-x",
            str(ROOT / "preflight-waloff-constructor-v16.gdb"), "--args", *argv],
            env=env, cwd=OUT, stdout=log, stderr=subprocess.STDOUT, timeout=60)
    observed = (OUT / "preflight.log").read_text()
    assert checked.returncode == 0 and "CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION" in observed
    expected = json.loads((PACKET / "config-preflight.json").read_text())["effective_configuration"]
    assert [line for line in observed.splitlines() if line.startswith("AXIOM_CONFIG ")] == [expected]
    state["state"] = "RUNNING"
    save()
    try:
        subprocess.run(["sudo", "-n", "chown", "ubuntu:ubuntu", RAW], check=True)
        subprocess.run(["sudo", "-n", "chmod", "0600", RAW], check=True)
        with (OUT / "run.log").open("w") as log:
            process = subprocess.Popen(argv, env=env, cwd=OUT, stdout=log, stderr=subprocess.STDOUT)
            state.update(native_pid=process.pid, native_start_ticks=
                         pathlib.Path(f"/proc/{process.pid}/stat").read_text().rsplit(")", 1)[1].split()[19])
            save()
            state["returncode"] = process.wait()
        text = (OUT / "run.log").read_text()
        assert state["returncode"] == 0
        assert not re.search(r"FATAL:|terminate called|Assertion .*failed|Segmentation fault", text)
        failures = re.findall(r"\[axiom-ycsb-read-failures\] not_found=(\d+) get_error=(\d+) decode_error=(\d+)", text)
        assert failures and all(row == ("0", "0", "0") for row in failures), failures
        counts = re.findall(r"\[READ: Count=(\d+)", text)
        assert counts and counts[-1] == "10000", counts
        assert "Load throughput" not in text
        assert "[shutdown]" in text and "io-errno=0" in text
        assert not re.search(r"io-errno=[1-9]", text)
        state.update(state="PASS", read_checks=10000, read_failures=failures,
                     run_log_sha256=hashlib.sha256((OUT / "run.log").read_bytes()).hexdigest())
    except BaseException as error:
        state.update(state="FAILED", error=repr(error))
        raise
    finally:
        subprocess.run(["sudo", "-n", "chown", "root:disk", RAW], check=True)
        subprocess.run(["sudo", "-n", "chmod", "0660", RAW], check=True)
        state["finished_utc"] = utc()
        save()
    print(json.dumps(state), flush=True)
