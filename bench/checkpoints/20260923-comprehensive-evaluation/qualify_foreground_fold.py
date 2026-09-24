#!/usr/bin/env python3
"""Rebuild/run existing cache, publication, recovery and changed fold gates."""
import json
import pathlib
import re
import subprocess

HERE = pathlib.Path(__file__).resolve().parent
BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')
OLD = HERE.parent / '20260923-shared-pipeline-cache/idle-final-gates.log'


def main():
    names = set(re.findall(r'Test\s+#\d+:\s+(\S+)\s+\.+\s+Passed', OLD.read_text()))
    assert len(names) == 38, 'prior gate list changed'
    names.update(('scan_fold_policy', 'scan_fold_accounting', 'young_run_fold',
                  'idle_fold', 'preterminal_fold', 'scan_merge_admission'))
    regex = '^(' + '|'.join(sorted(names)) + ')$'
    tests = json.loads(subprocess.check_output(
        ['ctest', '--show-only=json-v1', '-R', regex], cwd=BUILD / 'axiom-build'))['tests']
    assert {test['name'] for test in tests} == names, 'missing gate'
    targets = set()
    for test in tests:
        command = pathlib.Path(test['command'][0])
        assert command.parent == BUILD / 'axiom-build' and command.name.startswith('test_'), test
        targets.add(command.name)
    for label, argv in (
        ('build', ['cmake', '--build', str(BUILD), '--target', 'ycsb', *sorted(targets), '--parallel', '8']),
        ('gates', ['ctest', '--output-on-failure', '-j', '2', '-R', regex])):
        with (HERE / ('foreground-fold-qualified-' + label + '.log')).open('x') as log:
            subprocess.run(argv, cwd=BUILD / 'axiom-build', stdout=log, stderr=subprocess.STDOUT, check=True)
    print('PASS: all44 original/changed gates rebuilt and executed')


if __name__ == '__main__':
    main()
