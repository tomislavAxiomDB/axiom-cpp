#!/usr/bin/env python3
"""One complete pressure candidate, using the retained post-load driver/runner."""
import datetime
import hashlib
import json
import os
import pathlib
import runpy
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent
SERIES = ROOT / "relational-v12"
TOOLS = pathlib.Path("/mnt/nvme1/axiom-postload-image.20261015")
PROFILES = pathlib.Path("/mnt/nvme1/axiom-scan-empty-owner-release-full.20261011.233500")
BINARY = ROOT / "drivers-v12/axiom-relational-mixed-existing"
NAMESPACE = "axiom-postload-image-series28.20261020"
UNIT = "axiom-ycsb-eval-relational-pressure-service-v12.service"
SERIES.mkdir(exist_ok=True)
status = SERIES / "tracked-service.status"


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def append(**fields):
    with status.open("a") as out:
        for key, value in fields.items():
            out.write(f"{key}={value}\n")


assert not status.exists(), "this tracked run already exists"
append(state="RUNNING", unit=UNIT, service_pid=os.getpid(), started_utc=utc(),
       result_dir=SERIES, service_scope="user")
try:
    assert json.loads((ROOT / "validation-v12.json").read_text())["state"] == "PASS"
    build = json.loads((ROOT / "benchmark-build-v12.json").read_text())
    assert build["state"] == "PASS"
    assert hashlib.sha256(BINARY.read_bytes()).hexdigest() == build["binaries"][str(BINARY)]
    manifest = json.loads((ROOT / "source-v12-manifest.json").read_text())
    for name, digest in manifest["files"].items():
        assert hashlib.sha256((ROOT / "source-v12" / name).read_bytes()).hexdigest() == digest, name
    profile = json.loads((PROFILES / "snapshot_production_profile.json").read_text())
    mixed = json.loads((PROFILES / "relational_mixed_profile.json").read_text())
    assert mixed["warmup_seconds"] == 600 and mixed["measurement_seconds"] == 1800
    assert mixed["transaction_callers"] == 96
    assert mixed["weights"] == {"new-order": 45, "payment": 43, "order-status": 4,
                                "delivery": 4, "stock-level": 4}
    plan = dict(namespace=NAMESPACE, image=str(TOOLS / "series28/image"),
                load_binary=str(TOOLS / "accepted/axiom-relational-load-image"),
                arms=[dict(name="priced-fusion",
                           binary=str(BINARY),
                           label="v10 transfer-cohort pressure plus optional oversized resident fusion only; frozen source-v12",
                           env_override={"AXIOM_IO_SCHED_MODE": "pressure"})])
    (SERIES / "series.json").write_text(json.dumps(plan, indent=2) + "\n")
    env = dict(os.environ)
    for key in list(env):
        if key.startswith("AXIOM_") or key in ("LD_PRELOAD", "MALLOC_CONF", "MALLOC_ARENA_MAX"):
            del env[key]
    env.update(profile["environment"]["axiom"])
    env["AXIOM_IO_SCHED_MODE"] = "pressure"
    # Native profile comparison happens before CheckStorage and engine creation.
    argv = [str(BINARY), "--db",
            "/mnt/nvme1/axiom-snapshot-throughput.20261006.ide_rx2y/axiom/representative/db/" + NAMESPACE,
            "--profile", "validated-production-v1",
            "--profile-lock", str(PROFILES / "snapshot_production_profile.json"),
            "--target-records", "1000000000", "--districts", "10", "--customers", "3000",
            "--items", "100000", "--orders", "3000", "--lines", "10", "--stock-window", "20",
            "--stock-threshold", "20", "--writers", "16", "--readers", "96", "--seconds", "1800",
            "--queries", "10000", "--value-bytes", "128", "--validation-keys", "10000",
            "--mixed-profile", str(PROFILES / "relational_mixed_profile.json"), "--check-config", "1"]
    with (SERIES / "config-preflight.jsonl").open("w") as out, \
         (SERIES / "config-preflight.log").open("w") as err:
        result = subprocess.run(argv, env=env, cwd=SERIES, stdout=out, stderr=err, timeout=60)
    assert result.returncode == 0, "native configuration preflight failed"
    events = [json.loads(line) for line in (SERIES / "config-preflight.jsonl").read_text().splitlines()]
    config = next(event for event in events if event["event"] == "config")
    assert config["engine_config"] == profile["engines"]["axiom"]
    assert config["transaction_callers"] == 96 and config["mixed_profile"] == mixed
    append(configuration_preflight="PASS", binary_sha256=build["binaries"][str(BINARY)])
    # The unchanged runner acquires the serial lock, restores the saved image,
    # runs 600+1800 seconds, validates updated/reopened data, and extracts logs.
    sys.argv = [str(TOOLS / "series.py"), str(SERIES)]
    runpy.run_path(str(TOOLS / "series.py"), run_name="__main__")
    packet = SERIES / "priced-fusion"
    native_status = json.loads((packet / "run-status.json").read_text())
    assert native_status["returncode"] == 0 and native_status["permission_restore"] == "root:disk 660"
    append(state="EXITED", exit=0, finished_utc=utc())
except BaseException as error:
    append(state="FAILED", error=repr(error), finished_utc=utc())
    raise
