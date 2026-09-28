#!/usr/bin/env python3
"""Isolated reachable-geometry build and gates; never rebuild frozen libraries."""
import datetime
import fcntl
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import tempfile

import build_phases
import validate_phases

HERE = pathlib.Path(__file__).resolve().parent
REPO = build_phases.REPO
OLD = build_phases.OLD_BUILD


def properties(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines()
                if '=' in line and not line.startswith('#'))


def source_hashes():
    paths = subprocess.check_output(['git', 'ls-files', '-z', '--cached', '--others',
        '--exclude-standard', 'CMakeLists.txt', 'src', 'include', 'tests', 'third_party/YCSB-cpp'], cwd=REPO)
    return {p: build_phases.digest(REPO / p) for p in sorted(set(paths.decode().split('\0')))
            if p and (REPO / p).is_file()}


def main():
    build_phases.no_measurement()
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-reachable-gates.20260925.', dir='/home/ubuntu'))
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-reachable-build.', dir='/mnt/nvme1'))
    build = scratch / 'build'
    print('RESULT_ROOT=' + str(root), flush=True)
    (root / 'identity.json').write_text(json.dumps(dict(root=str(root), scratch=str(scratch), build=str(build)), indent=2))
    shutil.copy2(__file__, root / 'qualify_reachable.py')
    original = source_hashes()
    (root / 'source-hashes.json').write_text(json.dumps(original, indent=2))
    for name in ('src/trl_map.cpp', 'include/trl_map.h', 'tests/test_trl_reachable_incoming.cpp',
                 'tests/test_trl_reachable_database.cpp', 'tests/test_trl_memory_geometry.cpp', 'CMakeLists.txt'):
        target = root / 'source' / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / name, target)
    commands = []
    env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_')}
    env.update(TMPDIR=str(scratch), AXIOM_PRETERMINAL_FOLD='1')

    def run(label, argv, cwd=None, expected=0, run_env=None):
        print(datetime.datetime.now(datetime.timezone.utc).isoformat(), label, flush=True)
        commands.append(dict(label=label, argv=list(map(str, argv)), cwd=str(cwd or REPO), expected=expected))
        (root / 'commands.json').write_text(json.dumps(commands, indent=2))
        with (root / (label + '.log')).open('x') as out:
            result = subprocess.run(list(map(str, argv)), cwd=cwd or REPO,
                stdout=out, stderr=subprocess.STDOUT, env=run_env or env)
        assert result.returncode == expected, f'{label}: exit {result.returncode}; see {root / (label + ".log")}'

    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build_phases.no_measurement()
        try:
            # A new regression must reject the qualified pre-fix native library.
            old_core = OLD / 'axiom-build/libaxiom_core.a'
            assert build_phases.digest(old_core) == '325ec7f74f0df58508626649081c51ccba14301b44c875bc758d289d180a94b4'
            flag_lines = (OLD / 'axiom-build/CMakeFiles/test_trl_fresh_incoming.dir/flags.make').read_text().splitlines()
            flags = []
            for line in flag_lines:
                if line.startswith(('CXX_DEFINES = ', 'CXX_INCLUDES = ')):
                    flags.extend(shlex.split(line.split(' = ', 1)[1]))
            link = shlex.split((OLD / 'axiom-build/CMakeFiles/test_trl_fresh_incoming.dir/link.txt').read_text())
            libraries = link[link.index('-o') + 2:]
            old_test = scratch / 'test_reachable_old'
            run('old-test-build', ['/usr/bin/c++', '-O2', '-g', '-std=gnu++17', '-pthread', *flags,
                REPO / 'tests/test_trl_reachable_incoming.cpp', '-o', old_test, *libraries], OLD / 'axiom-build')
            run('old-test-red', [old_test], expected=1)
            assert 'reachable growth must retry a held sweep, not abort or block' in (root / 'old-test-red.log').read_text()
            cmake = ['cmake', '-S', REPO / 'third_party/YCSB-cpp', '-B', build,
                     '-DBIND_AXIOM=ON', '-DBUILD_TESTING=ON', '-DFETCHCONTENT_FULLY_DISCONNECTED=ON']
            for name in ('ABSEIL', 'NLOHMANN_JSON', 'XXHASH', 'ZSTD'):
                cmake.append('-DFETCHCONTENT_SOURCE_DIR_' + name + '=/home/ubuntu/axiom-cpp/build/_deps/' + name.lower() + '-src')
            run('configure', cmake)
            prior = HERE.parent / '20260925-close-admission/qualified-close-attempt2-gates.log'
            names = set(re.findall(r'Test\s+#\d+:\s+(\S+)\s+\.+\s+Passed', prior.read_text()))
            assert len(names) == 53, names
            names.update(('trl_reachable_incoming', 'trl_reachable_database', 'trl_memory_geometry', 'trl_fresh_incoming'))
            regex = '^(' + '|'.join(sorted(names)) + ')$'
            tests = json.loads(subprocess.check_output(['ctest', '--show-only=json-v1', '-R', regex],
                                                       cwd=build / 'axiom-build'))['tests']
            assert {t['name'] for t in tests} == names
            # CTest JSON omits commands when fresh-build executables do not
            # exist yet. The generated test file still records exact targets.
            registered = dict(re.findall(r'^add_test\((\S+) "([^"]+)"',
                (build / 'axiom-build/CTestTestfile.cmake').read_text(), re.M))
            assert names <= registered.keys()
            targets = sorted({pathlib.Path(registered[name]).name for name in names})
            run('build', ['cmake', '--build', build, '--target', 'ycsb', *targets, '--parallel', '8'])
            run('focused', ['ctest', '--output-on-failure', '-R', '^trl_(reachable_.*|fresh_incoming|memory_geometry)$'], build / 'axiom-build')
            run('gates', ['ctest', '--output-on-failure', '-j', '2', '-R', regex], build / 'axiom-build')
            profile_env = dict(env)
            profile_env.update(properties(build_phases.F_ROOT / 'runs/F-on/environment.txt'))
            before_profiles = {
                'tiny-static': pathlib.Path('/home/ubuntu/axiom-tiny-static-check.vst4kgqo/properties.txt'),
                'tiny-phases': pathlib.Path('/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build/qualification/axiom-on-phases/properties.txt')}
            for label, previous in before_profiles.items():
                arm = root / label
                arm.mkdir()
                p = properties(previous)
                p['axiom.dbpath'] = str(scratch / label / 'db')
                if 'phase.output' in p: p['phase.output'] = str(arm / 'phases.jsonl')
                config = arm / 'properties.txt'
                config.write_text(''.join(f'{k}={v}\n' for k, v in sorted(p.items())))
                run(label, [build / 'ycsb', '-db', 'axiom', '-P', config, '-s', '-load', '-run'], run_env=profile_env)
                log = (root / (label + '.log')).read_text()
                assert 'FATAL:' not in log and 'Load operations(ops): 1000000' in log
                if label == 'tiny-phases':
                    metrics = validate_phases.check_metrics(arm / 'phases.jsonl', 1000000, p['phase.schedule'], 8)
                    native = validate_phases.check_native(log, 'axiom', False, True, metrics)
                    (arm / 'validation.json').write_text(json.dumps(native, indent=2))
                else:
                    assert 'Run operations(ops): 10000' in log
            assert source_hashes() == original, 'sources changed during gate execution'
            assert build_phases.digest(old_core) == '325ec7f74f0df58508626649081c51ccba14301b44c875bc758d289d180a94b4'
            (root / 'result.json').write_text(json.dumps(dict(state='PASS', tests=sorted(names),
                gates=len(names), tiny_profiles=list(before_profiles), build=str(build),
                binary_sha256=build_phases.digest(build / 'ycsb'), frozen_native_unchanged=True), indent=2))
            print('PASS ' + str(root), flush=True)
        except BaseException as error:
            (root / 'result.json').write_text(json.dumps(dict(state='FAILED', error=str(error)), indent=2))
            raise


if __name__ == '__main__':
    main()
