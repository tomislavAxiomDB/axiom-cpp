#!/usr/bin/env python3
"""Rebuild original gates plus the new real rolling-size regression."""
import json
import argparse
import os
import hashlib
import pathlib
import re
import subprocess

HERE = pathlib.Path(__file__).resolve().parent
BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')
REPO = HERE.parents[2]

def sources():
    paths = subprocess.check_output(['git','ls-files','-z','--cached','--others','--exclude-standard',
        'CMakeLists.txt','src','include','tests','third_party/YCSB-cpp'],cwd=REPO).split(b'\0')
    return {p.decode():hashlib.sha256((REPO/p.decode()).read_bytes()).hexdigest()
        for p in sorted(set(paths)) if p and (REPO/p.decode()).is_file()}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--revision', choices=('v2', 'v3', 'v4', 'v5', 'v6', 'v7', 'v8', 'v9', 'v10'), default='v5')
    parser.add_argument('--attempt', type=int, default=1)
    args = parser.parse_args()
    assert args.attempt >= 1
    revision = args.revision + ('' if args.attempt == 1 else '-attempt'+str(args.attempt))
    original = sources()
    old = HERE.parent / '20260923-comprehensive-evaluation/foreground-fold-qualified-gates.log'
    names = set(re.findall(r'Test\s+#\d+:\s+(\S+)\s+\.+\s+Passed', old.read_text()))
    assert len(names) == 44
    names.update(('rolling_sizing','rolling_bottom','rolling_bottom_no_carry','run_generation'))
    if args.revision in ('v7', 'v8', 'v9', 'v10'): names.update(('grouped_scan_fold','rolling_sizing_crash'))
    if args.revision in ('v8', 'v9', 'v10'): names.add('optional_compaction_io')
    if args.revision == 'v10': names.add('sibling_scan_fold')
    if args.revision == 'v10':
        with (HERE/('qualified-'+revision+'-configure.log')).open('x') as out:
            subprocess.run(['cmake','-S',str(REPO/'third_party/YCSB-cpp'),'-B',str(BUILD)],
                stdout=out,stderr=subprocess.STDOUT,check=True)
    regex = '^(' + '|'.join(sorted(names)) + ')$'
    tests = json.loads(subprocess.check_output(
        ['ctest','--show-only=json-v1','-R',regex], cwd=BUILD/'axiom-build'))['tests']
    assert {t['name'] for t in tests} == names
    targets = sorted({'test_'+t['name'] if t['name'] == 'run_generation' else
        pathlib.Path(t['command'][0]).name for t in tests})
    for label, argv in (
        ('build', ['cmake','--build',str(BUILD),'--target','ycsb',*targets,'--parallel','8']),
        ('gates', ['ctest','--output-on-failure','-j','2','-R',regex])):
        with (HERE/('qualified-'+revision+'-'+label+'.log')).open('x') as out:
            subprocess.run(argv,cwd=BUILD/'axiom-build',stdout=out,stderr=subprocess.STDOUT,check=True,
                env={**os.environ, 'TMPDIR':'/mnt/nvme1', 'AXIOM_PRETERMINAL_FOLD':'1'})
    assert sources() == original, 'source changed during qualification'
    with (HERE/('qualified-'+revision+'-sources.json')).open('x') as out:
        json.dump(original,out,indent=2)
    print(f'PASS:{len(names)} rebuilt engine gates, unchanged sources')

if __name__ == '__main__':
    main()
