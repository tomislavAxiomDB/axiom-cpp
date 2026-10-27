"""Incrementally rebuild the sole changed engine translation unit in isolation."""
import datetime
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess

R = Path(__file__).resolve().parent
OLD = R / 'ycsb-v16'
OUT = R / 'ycsb-v17'
SOURCE = R / 'source-v17'
OUT.mkdir(exist_ok=False)
(OUT / 'axiom-build').mkdir()
state = dict(state='BUILDING', started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
             source_manifest_sha256=hashlib.sha256((R / 'source-v17-manifest.json').read_bytes()).hexdigest(),
             source=str(SOURCE), stages={}, reuse_scope='Reuse unchanged qualified v16 objects and exact dependency libraries; replace only compaction.cpp.o in a new archive. Original archive and executables are untouched.')

def save():
    (R / 'benchmark-build-v17.json').write_text(json.dumps(state, indent=2) + '\n')

def run(name, argv):
    state['current'] = name
    state['stages'][name] = dict(argv=list(map(str, argv)), started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
    save()
    with (R / ('build-v17-' + name + '.log')).open('w') as log:
        result = subprocess.run(argv, cwd=OLD, stdout=log, stderr=subprocess.STDOUT)
    state['stages'][name].update(returncode=result.returncode, finished_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
    save()
    if result.returncode != 0:
        raise RuntimeError(name + ' failed')

def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

save()
try:
    manifest = json.loads((R / 'source-v17-manifest.json').read_text())
    for name, expected in manifest['files'].items():
        assert digest(SOURCE / name) == expected, name
    flags = {}
    for line in (OLD / 'axiom-build/CMakeFiles/axiom_core.dir/flags.make').read_text().splitlines():
        if ' = ' in line:
            key, value = line.split(' = ', 1)
            flags[key] = shlex.split(value.replace('/source-v16/', '/source-v17/'))
    obj = OUT / 'compaction.cpp.o'
    run('compaction-object', ['/usr/bin/c++', *flags['CXX_DEFINES'], *flags['CXX_INCLUDES'],
        *flags['CXX_FLAGS'], '-c', SOURCE / 'src/compaction.cpp', '-o', obj])
    original = OLD / 'axiom-build/libaxiom_core.a'
    archive = OUT / 'axiom-build/libaxiom_core.a'
    original_sha = digest(original)
    shutil.copy2(original, archive)
    run('core-archive', ['ar', 'rcsD', archive, obj])
    members = subprocess.check_output(['ar', 't', original], text=True).splitlines()
    assert subprocess.check_output(['ar', 't', archive], text=True).splitlines() == members
    changed = []
    hashes = {}
    for name in members:
        before = hashlib.sha256(subprocess.check_output(['ar', 'p', original, name])).hexdigest()
        after = hashlib.sha256(subprocess.check_output(['ar', 'p', archive, name])).hexdigest()
        hashes[name] = dict(original=before, candidate=after)
        if before != after:
            changed.append(name)
    assert changed == ['compaction.cpp.o'], changed
    assert digest(original) == original_sha
    state['core_objects'] = hashes
    state['original_core_sha256'] = original_sha
    state['candidate_core_sha256'] = digest(archive)
    link = []
    for arg in shlex.split((OLD / 'CMakeFiles/ycsb.dir/link.txt').read_text()):
        if arg.startswith('-Wl,--dependency-file='):
            continue
        if arg == 'ycsb':
            arg = str(OUT / 'ycsb')
        elif arg == 'axiom-build/libaxiom_core.a':
            arg = str(archive)
        link.append(arg)
    run('ycsb-link', link)
    # The formatter does not implement this changed path. Preserve the exact
    # already-qualified executable and record its reuse explicitly.
    shutil.copy2(OLD / 'axiom-build/axiom-storage', OUT / 'axiom-build/axiom-storage')
    state['formatter_reused_unchanged'] = True
    state['binaries'] = {str(path): digest(path) for path in (OUT / 'ycsb', OUT / 'axiom-build/axiom-storage')}
    for name, expected in manifest['files'].items():
        assert digest(SOURCE / name) == expected, name
    assert digest(OLD / 'ycsb') == '58d6365b5b2f04e0c546e3c70ac18662acaa9395dd315e9a746eb9abd4f479e1'
    state['state'] = 'PASS'
except BaseException as error:
    state.update(state='FAILED', error=repr(error))
    raise
finally:
    state['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    save()
print(json.dumps({key: state.get(key) for key in ('state', 'binaries', 'finished_utc')}))
