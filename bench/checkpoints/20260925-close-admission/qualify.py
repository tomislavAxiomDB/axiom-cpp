#!/usr/bin/env python3
"""Rebuild and run the v10 gates plus the close-admission regression.

Logs/manifests stay on root EBS; binaries and temporary databases use NVMe.
No benchmark service, raw database or prior result is modified by this script.
"""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
PREVIOUS = HERE.parent / '20260924-relative-sizing'
sys.path.insert(0, str(PREVIOUS))
import qualify


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--attempt', type=int, required=True)
    args = parser.parse_args()
    assert args.attempt > 0
    prefix = HERE / f'qualified-close-attempt{args.attempt}'
    original = qualify.sources()
    names = set(re.findall(r'Test\s+#\d+:\s+(\S+)\s+\.+\s+Passed',
                          (PREVIOUS / 'qualified-v10-attempt2-gates.log').read_text()))
    assert len(names) == 52, names
    names.add('close_optional_compaction')
    env = {**os.environ, 'TMPDIR': '/mnt/nvme1', 'AXIOM_PRETERMINAL_FOLD': '1'}

    def run(label, argv, cwd=qualify.BUILD):
        print(datetime.datetime.now(datetime.timezone.utc).isoformat(), label, flush=True)
        with pathlib.Path(str(prefix) + '-' + label + '.log').open('x') as out:
            subprocess.run(argv, cwd=cwd, stdout=out, stderr=subprocess.STDOUT,
                           env=env, check=True)

    run('configure', ['cmake', '-S', str(qualify.REPO / 'third_party/YCSB-cpp'),
                      '-B', str(qualify.BUILD)])
    regex = '^(' + '|'.join(sorted(names)) + ')$'
    tests = json.loads(subprocess.check_output(
        ['ctest', '--show-only=json-v1', '-R', regex],
        cwd=qualify.BUILD / 'axiom-build'))['tests']
    assert {t['name'] for t in tests} == names
    targets = sorted({'test_run_generation' if t['name'] == 'run_generation' else
                      pathlib.Path(t['command'][0]).name for t in tests})
    run('build', ['cmake', '--build', str(qualify.BUILD), '--target', 'ycsb',
                  *targets, '--parallel', '8'])
    run('poll', [str(qualify.BUILD / 'axiom-build/test_rolling_sizing'), '--poll-only'])
    run('focused', ['ctest', '--output-on-failure', '-R', '^close_optional_compaction$'],
        qualify.BUILD / 'axiom-build')
    run('gates', ['ctest', '--output-on-failure', '-j', '2', '-R', regex],
        qualify.BUILD / 'axiom-build')
    assert qualify.sources() == original, 'source changed during qualification'
    with pathlib.Path(str(prefix) + '-sources.json').open('x') as out:
        json.dump(original, out, indent=2)
    with pathlib.Path(str(prefix) + '-result.json').open('x') as out:
        json.dump(dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                       gates=len(names), tests=sorted(names),
                       ycsb_sha256=hashlib.sha256((qualify.BUILD / 'ycsb').read_bytes()).hexdigest(),
                       qualifier_sha256=hashlib.sha256(pathlib.Path(__file__).read_bytes()).hexdigest(),
                       scope='correctness and close admission; no 5B performance claim'),
                  out, indent=2)
    print(f'PASS: {len(names)} rebuilt engine gates; sources unchanged', flush=True)


if __name__ == '__main__':
    main()
