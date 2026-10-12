#!/usr/bin/env python3
"""Copy verified qualification artifacts to the runner's hard-link filesystem."""
import hashlib
import json
import pathlib
import shutil
import subprocess

HERE = pathlib.Path(__file__).resolve().parent
config = json.loads((HERE / 'build.json').read_text())
source = pathlib.Path(config['qualification'])
output = pathlib.Path(config['export'])
assert json.loads((source / 'qualification-result.json').read_text())['state'] == 'QUALIFIED'
subprocess.run(['sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256'],
               cwd=source, check=True)
assert not output.exists(), 'do not overwrite a qualification packet'
shutil.copytree(source, output)
# Bind the copied artifacts, not just the originals on NVMe. The runner uses
# hard links for its binary and qualification evidence, and runs on root EBS.
manifest = output / 'qualified-artifacts.sha256'
manifest.unlink()
with (output / 'export-provenance.json').open('x') as stream:
    json.dump({'source': str(source), 'copy_verified_by_sha256': True}, stream, indent=2)
    stream.write('\n')
with manifest.open('x') as stream:
    for path in sorted(output.rglob('*')):
        if not path.is_file() or path == manifest:
            continue
        with path.open('rb') as content:
            digest = hashlib.file_digest(content, 'sha256').hexdigest()
        relative = path.relative_to(output)
        original = source / relative
        if original.exists():
            with original.open('rb') as content:
                assert digest == hashlib.file_digest(content, 'sha256').hexdigest(), relative
        stream.write(f'{digest}  {path}\n')
print(output)
