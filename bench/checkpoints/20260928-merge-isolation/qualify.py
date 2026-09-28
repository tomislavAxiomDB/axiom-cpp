#!/usr/bin/env python3
"""Build isolated optional merge engine on scratch; preserve evidence and binaries on root EBS."""
import fcntl
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys

REPO = pathlib.Path('/home/ubuntu/axiom-rolling-oversized')
HERE = pathlib.Path(__file__).resolve().parent
ROOT = pathlib.Path('/home/ubuntu/axiom-merge-isolation.20260928.vyHzzhKp')
BUILD = pathlib.Path('/mnt/nvme1/axiom-merge-isolation.dMcxINz4/build')
PRIOR = pathlib.Path('/home/ubuntu/axiom-growth-build.x0nnr9_k')
NAMES = ('compaction_executor compaction_route_pipeline compaction_read_pipeline scan_fold_policy optional_compaction_io grouped_scan_fold sibling_scan_fold '
         'close_optional_compaction rolling_sizing rolling_sizing_crash rolling_bottom '
         'rolling_bottom_no_carry compaction_reader_lifetime database_scan_feedback '
         'database_scan_coverage database_scan_gap_continuation database_scan_unpublished_gap '
         'flush_pipeline flush_pipeline_restart flush_compaction_handoff '
         'streaming_route_crash_recovery rolling_streaming_crash_recovery '
         'shared_pipeline_cache shared_pipeline_cache_idle_crash '
         'trl_reachable_incoming trl_reachable_database').split()


def digest(p):
    with pathlib.Path(p).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def sources():
    names = subprocess.check_output(['git', 'ls-files', '-z', '--cached', '--others',
        '--exclude-standard', 'include', 'src', 'tests', 'lib', 'CMakeLists.txt'], cwd=REPO).split(b'\0')
    return {p.decode(): digest(REPO / p.decode()) for p in sorted(set(names))
            if p and (REPO / p.decode()).is_file()}


def save(path, value):
    with path.open('x') as f:
        json.dump(value, f, indent=2)
        f.write('\n')


def run(label, argv, cwd=REPO, env=None):
    print(label, flush=True)
    save(ROOT / (label + '.command.json'), list(map(str, argv)))
    with (ROOT / (label + '.log')).open('x') as out:
        subprocess.run(argv, cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT, check=True)


def main():
    resume = sys.argv[1:] == ['--after-configure']
    assert resume or not sys.argv[1:]
    if not resume:
        ROOT.mkdir(exist_ok=True)
        (ROOT/'bin').mkdir()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        original = sources()
        if resume:
            assert json.loads((ROOT/'sources.json').read_text()) == original
            assert not (ROOT/'build.command.json').exists()
        else:
            save(ROOT/'sources.json', original)
            save(ROOT/'provenance.json', dict(base_commit=subprocess.check_output(
            ['git','rev-parse','HEAD'],cwd=REPO,text=True).strip(), build=str(BUILD),
            baseline=str(PRIOR), scope='required-worker isolation, mixed-byte issuance, all-resident rewrite economics'))
            with (ROOT/'candidate.patch').open('x') as f:
                subprocess.run(['git','diff','--','include','src','tests'],cwd=REPO,stdout=f,check=True)
            # New file is not in an ordinary unstaged diff; preserve exact bytes.
            (ROOT/'compaction_byte_pacer.h').write_bytes((REPO/'include/compaction_byte_pacer.h').read_bytes())
            run('configure', ['cmake','-S',REPO,'-B',BUILD,'-DCMAKE_BUILD_TYPE=Release',
                '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON', '-DBUILD_TESTING=ON',
                *[f'-DFETCHCONTENT_SOURCE_DIR_{name.upper()}=/home/ubuntu/axiom-cpp/build/_deps/{name}-src'
                  for name in ('xxhash','abseil','zstd','nlohmann_json')]])
        regex = '^(' + '|'.join(NAMES) + ')$'
        tests = json.loads(subprocess.check_output(['ctest','--show-only=json-v1','-R',regex],cwd=BUILD))['tests']
        assert {t['name'] for t in tests} == set(NAMES)
        # Fresh builds omit command from CTest JSON until the executable exists.
        declared = dict(re.findall(r'^add_test\((\w+) "([^"]+)"',
                                   (BUILD/'CTestTestfile.cmake').read_text(), re.M))
        targets = sorted({pathlib.Path(declared[name]).name for name in NAMES})
        run('build', ['cmake','--build',BUILD,'--target','axiom_core',*targets,'--parallel','8'])
        env = {**os.environ, 'TMPDIR':'/mnt/nvme1', 'AXIOM_PRETERMINAL_FOLD':'1'}
        run('gates', ['ctest','--output-on-failure','-j','2','-R',regex],cwd=BUILD,env=env)
        old = json.loads((PRIOR/'build-result.json').read_text())
        for path, expected in old['common_objects'].items():
            assert digest(path) == expected, path
        # Keep the SAME common driver, adapters and dependency libraries.
        # Only the newly rebuilt engine library changes in these link commands.
        for command in json.loads((PRIOR/'commands.json').read_text()):
            if command['label'] not in ('link-axiom','link-native-axiom'): continue
            args = [str(BUILD/'libaxiom_core.a') if a.endswith('/libaxiom_core.a') else a
                    for a in command['argv']]
            output = 'native-axiom' if command['label']=='link-native-axiom' else 'axiom'
            args[args.index('-o')+1] = str(ROOT/'bin'/output)
            run(command['label'], args)
        assert original == sources(), 'source changed during qualification'
        save(ROOT/'build-result.json', dict(state='ENGINE_GATES_PASS_NATIVE_REQUIRED',
            binaries={p.name:digest(p) for p in (ROOT/'bin').iterdir()},
            tests=NAMES, common_driver='unchanged qualified extended-growth objects',
            native_library_sha256=digest(BUILD/'libaxiom_core.a')))
        print('PASS engine gates; native growth qualification still required',flush=True)


if __name__ == '__main__':
    main()
