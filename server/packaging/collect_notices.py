#!/usr/bin/env python3
"""Collect exact local source provenance and available dependency notices.

This records supplied files and missing notices; it does not assign a license
to Axiom or its vendored components, or determine distribution permissions.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--qualification', type=Path, required=True)
    parser.add_argument('--runtime-inventory', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    build = args.build.resolve()
    cache = (build / 'CMakeCache.txt').read_text()

    def setting(name):
        return Path(re.search(r'^' + re.escape(name) + r':[^=]+=(.*)$', cache, re.M)[1])

    source = setting('CMAKE_HOME_DIRECTORY')
    receipt = json.loads(args.qualification.read_text())
    assert receipt['state'] == 'PASS'
    daemon_sha = sha(build / 'server/axiomd')
    assert daemon_sha == receipt['artifacts_sha256']['axiomd']
    runtime = json.loads(args.runtime_inventory.read_text())
    assert runtime['schema'] == 'axiom-local-runtime-inventory-v1'
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    notices = out / 'notices'
    notices.mkdir()
    components = []
    missing = []

    def copy_notice(name, path):
        target = notices / name
        shutil.copyfile(path, target)
        return {'path': str(target.relative_to(out)), 'sha256': sha(target), 'source_path': str(path)}

    def source_component(name, root, trees=None):
        paths = []
        if trees:
            for tree in trees:
                paths.extend(p for p in (root / tree).rglob('*') if p.is_file())
        else:
            paths = [p for p in root.rglob('*') if p.is_file() and '.git' not in p.relative_to(root).parts]
        files = {str(p.relative_to(root)): sha(p) for p in sorted(paths)}
        manifest = out / (name + '-source-files.json')
        manifest.write_text(json.dumps(files, indent=2) + '\n')
        revision = subprocess.run(['git', '-C', str(root), 'rev-parse', '--verify', 'HEAD'],
                                  capture_output=True, text=True)
        found = [p for p in sorted(root.iterdir()) if p.is_file() and
                 (p.name.startswith(('LICENSE', 'COPYING', 'NOTICE')) or p.name.lower() == 'copyright')]
        entry = {'name': name, 'source_path': str(root), 'source_manifest': manifest.name,
                 'source_manifest_sha256': sha(manifest),
                 'notices': [copy_notice(name + '-' + p.name, p) for p in found]}
        if revision.returncode == 0:
            entry['repository_head'] = revision.stdout.strip()
            entry['repository_head_is_snapshot_identity'] = False
        if not found:
            missing.append(name)
            entry['license_status'] = 'not declared by a top-level notice in the supplied source'
        components.append(entry)

    source_component('axiom', source, ['include', 'src', 'server'])
    source_component('rinne', source / 'lib/rinne')
    for name in ['abseil', 'nlohmann_json', 'xxhash', 'zstd']:
        source_component(name, setting('FETCHCONTENT_SOURCE_DIR_' + name.upper()))
    lock = source / 'server/deps/grpc-runtime.lock.json'
    grpc_lock = json.loads(lock.read_text())
    components.append({'name': 'grpc-private-runtime', 'source_package': grpc_lock['source_package'],
                       'source_version': grpc_lock['source_version'], 'archives': grpc_lock['archives'],
                       'patch': grpc_lock['patch'],
                       'notices': [copy_notice('grpc-copyright', Path('/usr/share/doc/libgrpc29t64/copyright'))]})
    packages = {lib['package']: lib['version'] for lib in runtime['libraries'] if not lib['bundled']}
    for name, version in sorted(packages.items()):
        path = Path('/usr/share/doc') / name / 'copyright'
        entry = {'name': name, 'version': version, 'kind': 'external runtime package', 'notices': []}
        if path.is_file():
            entry['notices'].append(copy_notice(name + '-copyright', path))
        else:
            missing.append(name)
        components.append(entry)
    # Debian copyright files may refer to these common texts instead of
    # reproducing them. Retain the local texts alongside the collected notices.
    for path in sorted(Path('/usr/share/common-licenses').iterdir()):
        if path.is_file():
            copy_notice('common-' + path.name, path)
    shutil.copyfile(args.runtime_inventory, out / 'runtime-inventory.json')
    inventory = {'schema': 'axiom-source-notices-v1', 'daemon_unstripped_sha256': daemon_sha,
                 'qualification_sha256': sha(args.qualification), 'components': components,
                 'missing_top_level_notices': missing,
                 'scope': 'Source file hashes, supplied notices and exact runtime inventory; no inferred project license or release permission.'}
    (out / 'inventory.json').write_text(json.dumps(inventory, indent=2) + '\n')
    manifest = {str(p.relative_to(out)): sha(p) for p in sorted(out.rglob('*')) if p.is_file()}
    (out / 'manifest.json').write_text(json.dumps({'schema': 'axiom-source-notices-manifest-v1',
        'daemon_unstripped_sha256': daemon_sha, 'files': manifest}, indent=2) + '\n')
    print(json.dumps({'state': 'COLLECTED', 'components': len(components), 'missing_top_level_notices': missing}))


if __name__ == '__main__':
    main()
