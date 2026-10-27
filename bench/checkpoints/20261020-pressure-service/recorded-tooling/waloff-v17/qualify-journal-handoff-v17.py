"""Run retained compaction/recovery checks against the corrected core archive."""
from concurrent.futures import ThreadPoolExecutor
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess

R = Path(__file__).resolve().parent
BASE = R / 'release-v16'
LIBS = R / 'ycsb-v16'
SOURCE = R / 'source-v17'
OUT = R / 'journal-handoff-checks-v17'
OUT.mkdir(exist_ok=False)
(OUT / 'tmp').mkdir()
selected = json.loads((R / 'journal-handoff-regression/integration-selection.json').read_text())
names = {item['name'] for item in selected}
lines = []
commands = {}
for line in (BASE / 'CTestTestfile.cmake').read_text().splitlines():
    match = re.match(r'(add_test|set_tests_properties)\(([^ ]+)', line)
    if not match or match[2] not in names:
        continue
    lines.append(line.replace(str(BASE), str(OUT)).replace('/source-v16/', '/source-v17/'))
    if match[1] == 'add_test':
        parts = shlex.split(line[len('add_test('):-1])
        commands[parts[0]] = parts[1:]
assert set(commands) == names
targets = sorted({Path(command[0]).name for command in commands.values()})
new_test = R / 'journal-handoff-regression/candidate-v2'
assert hashlib.sha256((SOURCE / 'src/compaction.cpp').read_bytes()).digest() == hashlib.sha256((R / 'journal-handoff-regression/candidate-compaction-v2.cpp').read_bytes()).digest()
assert hashlib.sha256((SOURCE / 'tests/test_inline_route_journal.cpp').read_bytes()).digest() == hashlib.sha256((R / 'journal-handoff-regression/regression-v2.cpp').read_bytes()).digest()
lines += ['add_test(inline_route_journal "' + str(new_test) + '")', 'set_tests_properties(inline_route_journal PROPERTIES TIMEOUT 30)']
(OUT / 'CTestTestfile.cmake').write_text('\n'.join(lines) + '\n')
state = dict(state='BUILDING', started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
             source_manifest_sha256=hashlib.sha256((R / 'source-v17-manifest.json').read_bytes()).hexdigest(),
             targets=targets, tests=sorted(names | {'inline_route_journal'}),
             original_settings='Original CTest arguments, per-test environment, timeouts, and source assertions retained. Run under pressure I/O scheduling; temporary correctness databases are separate from raw benchmark storage.')
path = R / 'validation-v17.json'

def save():
    path.write_text(json.dumps(state, indent=2) + '\n')

def build(target):
    metadata = BASE / ('CMakeFiles/' + target + '.dir')
    flags = {}
    for line in (metadata / 'flags.make').read_text().splitlines():
        if ' = ' in line:
            key, value = line.split(' = ', 1)
            flags[key] = shlex.split(value.replace('/source-v16/', '/source-v17/'))
    link = []
    steps = []
    for arg in shlex.split((metadata / 'link.txt').read_text()):
        if arg.startswith('-Wl,--dependency-file='):
            continue
        if arg.startswith('CMakeFiles/' + target + '.dir/') and arg.endswith('.o'):
            relative = arg.split('.dir/', 1)[1][:-2]
            source = SOURCE / relative
            assert source.is_file(), source
            output = OUT / 'objects' / target / (relative + '.o')
            output.parent.mkdir(parents=True, exist_ok=True)
            steps.append(['/usr/bin/c++', *flags['CXX_DEFINES'], *flags['CXX_INCLUDES'], *flags['CXX_FLAGS'], '-c', str(source), '-o', str(output)])
            arg = str(output)
        elif arg == target:
            arg = str(OUT / target)
        elif arg == 'libaxiom_core.a':
            arg = str(R / 'ycsb-v17/axiom-build/libaxiom_core.a')
        elif arg == 'lib/rinne/librinne_rt.a':
            arg = str(LIBS / 'axiom-build/lib/rinne/librinne_rt.a')
        elif arg.startswith('_deps/'):
            arg = str(LIBS / arg)
        link.append(arg)
    steps.append(link)
    (OUT / (target + '-build.json')).write_text(json.dumps(steps, indent=2) + '\n')
    with (OUT / (target + '-build.log')).open('w') as log:
        for argv in steps:
            subprocess.run(argv, cwd=LIBS, stdout=log, stderr=subprocess.STDOUT, check=True)
    return target

save()
try:
    assert json.loads((R / 'benchmark-build-v17.json').read_text())['state'] == 'PASS'
    with ThreadPoolExecutor(max_workers=4) as pool:
        state['built'] = list(pool.map(build, targets))
    env = dict(os.environ, TMPDIR=str(OUT / 'tmp'), AXIOM_IO_SCHED_MODE='pressure')
    state.update(state='RUNNING', environment={'TMPDIR': env['TMPDIR'], 'AXIOM_IO_SCHED_MODE': env['AXIOM_IO_SCHED_MODE']})
    save()
    with (OUT / 'ctest.log').open('w') as log:
        result = subprocess.run(['ctest', '--test-dir', str(OUT), '--output-on-failure', '-j4', '--output-junit', str(OUT / 'ctest.xml')], env=env, stdout=log, stderr=subprocess.STDOUT)
    state.update(state='PASS' if result.returncode == 0 else 'FAILED', returncode=result.returncode)
except BaseException as error:
    state.update(state='FAILED', error=repr(error))
    raise
finally:
    state['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    save()
print(json.dumps({k: state.get(k) for k in ('state', 'returncode', 'tests', 'finished_utc')}))
