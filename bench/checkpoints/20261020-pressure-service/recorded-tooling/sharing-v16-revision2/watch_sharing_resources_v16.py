#!/usr/bin/env python3
"""Observe the queued KV runs; never launch or stop a benchmark."""
import json
import subprocess
import time
from pathlib import Path

R = Path(__file__).resolve().parent
while True:
    controller = json.loads((R / "sharing-v16-status.json").read_text())
    if controller["state"] in ("FAILED", "SHARING_COMPLETE_AWAITING_REVIEW"):
        print(controller["state"], flush=True)
        break
    if controller["state"].startswith("RUNNING_"):
        letter = controller["current"].lower()
        assert letter in tuple("abcdef")
        version = "sharing-" + letter + "-v16"
        prep_path = R / f"preparation-{version}.json"
        if prep_path.exists():
            prep = json.loads(prep_path.read_text())
            packet = Path(prep["kv"]["result_dir"])
            status = dict(line.split("=", 1) for line in
                          (packet / "tracked-service.status").read_text().splitlines() if "=" in line)
            assert status["unit"] == prep["kv"]["unit"]
            if status["state"] == "RUNNING":
                if not (packet / "native-identity.json").exists():
                    subprocess.run(["python3", "-B", str(R / f"monitor_kv_sharing_{letter}_v16.py")],
                                   stdout=subprocess.DEVNULL, check=True)
                if (packet / "native-identity.json").exists():
                    sample = subprocess.check_output(
                        ["python3", "-B", str(R / "measure_kv_sharing_v16.py"), version], text=True)
                    if sample.strip():
                        path = R / f"{version}-latest-resources.json"
                        temporary = path.with_suffix(".tmp")
                        temporary.write_text(sample)
                        temporary.replace(path)
    time.sleep(5)
