#!/usr/bin/env python3
"""Separate read/decode correctness check; no representative throughput claim."""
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
PACKET = pathlib.Path(json.loads((ROOT / "preparation-sharing-d-v16.json").read_text())["kv"]["result_dir"])
OUT = ROOT / "kv-sharing-d-v16-reopen"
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
    build = json.loads((ROOT / "benchmark-builsharing-d-v16.json").read_text())
    binary = PACKET / "ycsb"
    assert hashlib.sha256(binary.read_bytes()).hexdigest() == build["binaries"][str(ROOT / "ycsb-v16/ycsb")]
    OUT.mkdir(exist_ok=False)
    state = dict(state="PREFLIGHT", started_utc=utc(), pid=os.getpid(),
                 purpose="10000 known-loaded key read/decode checks after normal close; no throughput comparison")
    save()
    argv = shlex.split((PACKET / "command.txt").read_text())
    argv.remove("-load")
    changes = {"operationcount": "10000", "readproportion": "1",
               "scanproportion": "0", "insertproportion": "0", "updateproportion": "0", "readmodifywriteproportion": "0", "requestdistribution": "uniform"}
    for i, value in enumerate(argv):
        key, sep, _ = value.partition("=")
        if sep and key in changes:
            argv[i] = key + "=" + changes[key]
    env = dict(os.environ, TZ="UTC", LC_ALL="C")
    for key in list(env):
        if key.startswith("AXIOM_") or key in ("LD_PRELOAD", "MALLOC_CONF", "MALLOC_ARENA_MAX"):
            del env[key]
    env.update(dict(line.split("=", 1) for line in (PACKET / "environment.txt").read_text().splitlines()))
    state.update(argv=argv, environment={k: v for k, v in env.items()
                                      if k.startswith("AXIOM_") or k == "MALLOC_ARENA_MAX"})
    save()
    with (OUT / "preflight.log").open("w") as log:
        checked = subprocess.run(["gdb", "--batch", "--nx", "-x",
            str(ROOT / "preflight-sharing-constructor-v16.gdb"), "--args", *argv],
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
