#!/usr/bin/env python3
"""Guard frozen v16, exact KV profile, and preserved completed TX15 evidence."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import sys

ROOT = Path(__file__).resolve().parent
def load(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

action = sys.argv[1]
if action == "candidate":
    packet = Path(sys.argv[2])
    launch = dict(line.split("=", 1) for line in (packet / "launch.env").read_text().splitlines())
    assert launch["sched_mode"] == "pressure" and launch["flush_exempt"] == "1"
    assert launch["records"] == "1000000000" and launch["operations"] == "30000000"
    assert json.loads((ROOT / "validation-v16.json").read_text())["state"] == "PASS"
    build = json.loads((ROOT / "benchmark-build-v16.json").read_text())
    assert build["state"] == "PASS"
    manifest = json.loads((ROOT / "sourcsharing-e-v16-manifest.json").read_text())
    for name, digest in manifest["files"].items():
        assert hashlib.sha256((ROOT / "sourcsharing-e-v16" / name).read_bytes()).hexdigest() == digest, name
    for name, target in manifest["symlinks"].items():
        assert os.readlink(ROOT / "sourcsharing-e-v16" / name) == target, name
    binary = packet / "ycsb"
    assert hashlib.sha256(binary.read_bytes()).hexdigest() == build["binaries"][str(ROOT / "ycsb-v16/ycsb")]
    storage = ROOT / "kv/bin/axiom-storage"
    assert hashlib.sha256(storage.read_bytes()).hexdigest() == build["binaries"][str(ROOT / "ycsb-v16/axiom-build/axiom-storage")]
    load("kv_preflight_sharing_e_v16").check(binary, packet, ROOT / "kv/storage_pool_ycsb.properties")
elif action == "backup":
    assert os.geteuid() == 0
    whole = load('whole_pool_image')
    whole.preflight()
    image = ROOT / 'whole-pool-before-kv'
    receipt = json.loads((image / 'verified.json').read_text())
    assert receipt['state'] == 'VERIFIED'
    assert hashlib.sha256((image / 'index.json').read_bytes()).hexdigest() == receipt['index_sha256']
    index = whole.verify(image)
    # Recheck the predecessor's inactive identity through the owning user's bus.
    import sharing_v16_common as common
    verified = common.check_predecessor('e', check_catalog=True)
    print(json.dumps(dict(state='BACKUP_AND_PREDECESSOR_VERIFIED', original_backup_units=len(index['units']), predecessor=verified)))
elif action == "invocation":
    packet = Path(sys.argv[2])
    receipt = json.loads((packet / "config-preflight.json").read_text())
    observed_env = dict(line.split("=", 1) for line in (packet / "environment.txt").read_text().splitlines())
    assert observed_env == receipt["environment"], "environment differs from preflight"
    assert shlex.split((packet / "command.txt").read_text()) == receipt["argv"], "argv differs from preflight"
else:
    raise RuntimeError("unknown action")
