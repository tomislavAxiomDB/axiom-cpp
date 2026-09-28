#!/usr/bin/env python3
"""ASan/UBSan for the complete TRLMap translation unit and its directed tests."""
import argparse
import fcntl
import json
import os
import pathlib
import shlex
import subprocess
import tempfile

import build_phases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qualification', type=pathlib.Path)
    args = parser.parse_args()
    q = args.qualification.resolve()
    assert json.loads((q / 'result.json').read_text())['state'] == 'PASS'
    identity = json.loads((q / 'identity.json').read_text())
    build = pathlib.Path(identity['build']) / 'axiom-build'
    output = q / 'sanitizers'
    output.mkdir()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-reachable-sanitized.', dir='/mnt/nvme1'))
    expected = json.loads((q / 'source-hashes.json').read_text())
    files = ('src/trl_map.cpp', 'include/trl_map.h', 'tests/test_trl_reachable_incoming.cpp',
             'tests/test_trl_memory_geometry.cpp')
    for file in files:
        assert build_phases.digest(build_phases.REPO / file) == expected[file]
    env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_')}
    env.update(TMPDIR=str(scratch), AXIOM_TRLMAP_VALIDATE='1',
               ASAN_OPTIONS='detect_leaks=1:abort_on_error=1', UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
    flags = []
    for line in (build / 'CMakeFiles/test_trl_reachable_incoming.dir/flags.make').read_text().splitlines():
        if line.startswith(('CXX_DEFINES = ', 'CXX_INCLUDES = ')):
            flags.extend(shlex.split(line.split(' = ', 1)[1]))
    command = shlex.split((build / 'CMakeFiles/test_trl_reachable_incoming.dir/link.txt').read_text())
    libraries = command[command.index('-o') + 2:]
    compile_flags = ['-O1', '-g1', '-std=gnu++17', '-pthread', '-fno-omit-frame-pointer',
                     '-fsanitize=address,undefined', '-fno-sanitize-recover=all', *flags]
    commands = []

    def run(name, argv):
        print(name, flush=True)
        commands.append(dict(name=name, argv=list(map(str, argv))))
        (output / 'commands.json').write_text(json.dumps(commands, indent=2))
        with (output / (name + '.log')).open('x') as log:
            subprocess.run(list(map(str, argv)), cwd=build, env=env, stdout=log,
                           stderr=subprocess.STDOUT, check=True)

    build_phases.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build_phases.no_measurement()
        run('compile-trl-map', ['/usr/bin/c++', *compile_flags, '-c',
                              build_phases.REPO / 'src/trl_map.cpp', '-o', scratch / 'trl_map.o'])
        for test in ('trl_reachable_incoming', 'trl_memory_geometry'):
            binary = scratch / test
            run('build-' + test, ['/usr/bin/c++', *compile_flags,
                build_phases.REPO / ('tests/test_' + test + '.cpp'), scratch / 'trl_map.o',
                '-o', binary, *libraries])
            for repeat in range(3):
                run(test + '-' + str(repeat), [binary])
        for file in files:
            assert build_phases.digest(build_phases.REPO / file) == expected[file]
        (output / 'result.json').write_text(json.dumps(dict(state='PASS', repetitions=3,
            instrumentation='ASan+UBSan: entire src/trl_map.cpp and both test translation units; dependency libraries uninstrumented',
            structural_validation=True, leak_detection=True, scratch=str(scratch)), indent=2))
        print('PASS ' + str(output), flush=True)


if __name__ == '__main__':
    main()
