#!/usr/bin/env python3
"""Read-only catalog/non-payload capture of failed D shutdown before normal recovery."""
import datetime
import hashlib
import importlib.util
import json
import os
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("whole", ROOT / "whole_pool_image.py")
whole = importlib.util.module_from_spec(spec)
spec.loader.exec_module(whole)
whole.preflight()
assert json.loads((ROOT / "kv-waloff-d-v16-reopen/status.json").read_text())["state"] == "FAILED"
out = ROOT / "kv-waloff-d-v16-failed-pool-evidence"
out.mkdir(exist_ok=False)
(out / "files").mkdir()
info, nodes, _ = whole.p.catalog()
catalog = whole.p.frozen(nodes)
(out / "catalog.json").write_text(json.dumps(dict(geometry=info, nodes=catalog)) + "\n")
files = {}
fd = os.open(whole.p.DEVICE, os.O_RDONLY | os.O_CLOEXEC)
try:
    for number, (name, node) in enumerate(sorted(nodes.items())):
        if node["directory"] or pathlib.PurePosixPath(os.fsdecode(name)).suffix in whole.p.DATA_EXT:
            continue
        blocks = []
        for unit, mask in node["allocations"]:
            block = bytearray(os.pread(fd, whole.p.UNIT, info["data_start_bytes"] + unit * whole.p.UNIT))
            assert len(block) == whole.p.UNIT
            for page in range(whole.p.UNIT // 4096):
                if not (mask >> page) & 1:
                    block[page * 4096:(page + 1) * 4096] = bytes(4096)
            blocks.append(block)
        body = b"".join(blocks)[:node["size"]]
        assert len(body) == node["size"]
        path = out / "files" / str(number)
        path.write_bytes(body)
        files[name.hex()] = dict(path=str(path.relative_to(out)), bytes=len(body),
                                sha256=hashlib.sha256(body).hexdigest())
finally:
    os.close(fd)
_, after, _ = whole.p.catalog()
assert whole.p.frozen(after) == catalog
receipt = dict(state="PRESERVED", created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
               catalog_sha256=whole.catalog_digest(nodes), files=files, nodes=len(nodes),
               note="Failed shutdown state before corrected normal recovery. Catalog and non-payload files only; this is not a full database image. Original failure status remains FAILED.")
(out / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
print(json.dumps({k: v for k, v in receipt.items() if k != "files"}), flush=True)
