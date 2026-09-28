#!/usr/bin/env python3
"""Deferred common-driver-only build after every larger-cache measurement."""
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import build_frontier as prior

HERE = pathlib.Path(__file__).resolve().parent
PREDECESSOR = pathlib.Path('/home/ubuntu/axiom-cache-frontier.20260926.mrcqggdj')
SOURCE_FILES = ('offered_driver.cc', 'offered_workload.h', 'offered_value_lengths.h',
                'phase_metrics.cc', 'phase_metrics.h', 'value_size_metrics.h',
                'offered_missing_gets.h', 'offered_schedule.h', 'measurements.h', 'db_wrapper.h',
                'mixgraph_model.h', 'offered_mixgraph.h', 'growth_key_model.h')
TEST_FILES = ('test_value_lengths.cc', 'test_value_metrics.cc', 'test_variable_native.cc',
              'test_offered_driver.cc', 'test_offered_output.py')


def predecessor_complete():
    state = json.loads((PREDECESSOR / 'status.json').read_text())
    assert state['state'] == 'INITIAL_CACHE_FRONTIER_COMPLETE', 'cache frontier still owns measurements'
    prior.base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=PREDECESSOR)
    reports = json.loads((PREDECESSOR / 'comparison.json').read_text())
    assert len(reports) == 12
    for report in reports:
        prior.base.completed(pathlib.Path(report['root']))
        assert all(p['generator_qualified'] for p in report['phases'])
    return reports


def commands(root, scratch):
    original = json.loads((prior.PRIOR / 'commands.json').read_text())
    old = json.loads((prior.PRIOR / 'build-result.json').read_text())
    # Rebuild ALL common objects (including users of the changed Metrics
    # constructor/ObservedDB layout), but retain the qualified adapter objects.
    remap = {p: str(scratch / pathlib.Path(p).name) for p in old['common_objects']}
    old_scratch = pathlib.Path(next(iter(old['common_objects']))).parent
    remap[str(old_scratch / 'ycsbc.o')] = str(scratch / 'ycsbc.o')
    remap[str(old_scratch / 'test-phase-native.o')] = str(scratch / 'test-variable-native.o')
    selected = []
    for item in original:
        argv, label = item['argv'], item['label']
        compile_common = label.startswith('compile-') and '-c' in argv and \
            pathlib.Path(argv[argv.index('-c') + 1]).parent == prior.PRIOR / 'source/core'
        link_native = label in ('link-axiom', 'link-rocks', 'link-splinter',
                                'link-native-axiom', 'link-native-rocks', 'link-native-splinter')
        if not (compile_common or link_native):
            continue
        changed = []
        for arg in argv:
            arg = remap.get(arg, arg)
            arg = arg.replace(str(prior.PRIOR / 'source'), str(root / 'source'))
            arg = arg.replace(str(prior.PRIOR / 'bin'), str(root / 'bin'))
            changed.append(arg)
        selected.append(dict(label=label, argv=changed))
    assert len(selected) == len(old['common_objects']) + 1 + 6
    return selected


def build(root, *, predecessor_check=None, source_directory='variable-source',
          native_test='test_variable_native', additional_tests=(),
          documentation='VARIABLE-RECORDS.md', manifest='variable-build.sha256', calibrations=None,
          profile_driver_test=None, profile_output_test='test_mixgraph_output.py', extra_driver_tests=()):
    # Optional profile parameters are used only by new frozen successor packets.
    # Already submitted packets retain their own immutable copy of this builder.
    predecessor_check = predecessor_check or predecessor_complete
    predecessor_check(); prior.support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        predecessor_check(); prior.support.no_measurement()
        assert root.parent == pathlib.Path('/home/ubuntu') and not root.exists(), 'new durable build root required'
        assert shutil.disk_usage(root.parent).free >= 1536 * 2**20, 'variable build evidence headroom'
        prior.base.command('sha256sum', '--check', '--quiet', 'offered-build.sha256', cwd=prior.PRIOR)
        old = json.loads((prior.PRIOR / 'build-result.json').read_text())
        root.mkdir(); (root / 'bin').mkdir()
        shutil.copytree(prior.PRIOR / 'source', root / 'source')
        for name in SOURCE_FILES:
            shutil.copy2(HERE / source_directory / name, root / 'source/core' / name)
        extra_files = tuple(test + '.cc' for test in additional_tests)
        if profile_driver_test:
            extra_files += (profile_driver_test + '.cc', 'test_mixgraph_output.py', profile_output_test)
        extra_files += tuple(name for test, output in extra_driver_tests for name in (test+'.cc',output))
        for name in dict.fromkeys((*TEST_FILES, *extra_files, native_test + '.cc', 'build_variable.py',
                     documentation, 'validate_offered.py', 'validate_phases.py', 'test_phase_output.py')):
            shutil.copy2(HERE / name, root / name)
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-variable-build.', dir='/mnt/nvme1'))
        (root / 'scratch.json').write_text(json.dumps(dict(path=str(scratch), disposable=True), indent=2))
        planned = commands(root, scratch)
        native_object = scratch / (native_test.replace('_', '-') + '.o')
        for item in planned:
            item['argv'] = [str(native_object) if arg == str(scratch / 'test-variable-native.o') else arg
                            for arg in item['argv']]
        # At packet creation only the small, immutable adapter objects are
        # hashed. All large library/source manifests are checked here, idle.
        for path, digest in json.loads((HERE / 'adapter-inputs.json').read_text()).items():
            assert prior.support.digest(pathlib.Path(path)) == digest, path
        for path, digest in old['native_libraries'].items():
            assert prior.support.digest(pathlib.Path(path)) == digest, path
        os.link(prior.PRIOR / 'bin/libsplinterdb.so', root / 'bin/libsplinterdb.so')
        log = []
        def run(label, argv):
            log.append(dict(label=label, argv=list(map(str, argv))))
            (root / 'commands.json').write_text(json.dumps(log, indent=2))
            with (root / (label + '.log')).open('x') as out:
                subprocess.run(list(map(str, argv)), stdout=out, stderr=subprocess.STDOUT, check=True)
        common = planned[0]['argv'][:planned[0]['argv'].index('-c')]
        for item in planned:
            if item['label'].startswith('compile-'):
                run(item['label'], item['argv'])
        objects = [scratch / pathlib.Path(path).name for path in old['common_objects']]
        hdr = next(path for path in old['native_libraries'] if path.endswith('libhdr_histogram_static.a'))
        for test in ('test_value_lengths', 'test_value_metrics', 'test_offered_driver', *additional_tests):
            run('link-' + test, [*common, root / (test + '.cc'), *objects, hdr, '-lz', '-o', scratch / test])
        run('compile-profile-native', [*common, '-c', root / (native_test + '.cc'), '-o', native_object])
        run('value-length-tests', [scratch / 'test_value_lengths'])
        run('value-metric-tests', [scratch / 'test_value_metrics'])
        for test in additional_tests: run(test, [scratch / test])
        (root / 'directed').mkdir()
        run('offered-directed-tests', [scratch / 'test_offered_driver', root / 'directed'])
        run('offered-directed-accounting', [sys.executable, '-B', root / 'test_offered_output.py', root / 'directed'])
        if profile_driver_test:
            run('link-profile-driver', [*common, root / (profile_driver_test + '.cc'), *objects,
                                       hdr, '-lz', '-o', scratch / profile_driver_test])
            (root / 'profile-directed').mkdir()
            run('profile-directed-tests', [scratch / profile_driver_test, root / 'profile-directed'])
            run('profile-directed-accounting', [sys.executable, '-B', root / profile_output_test,
                                                root / 'profile-directed'])
        for test, output_test in extra_driver_tests:
            run('link-' + test, [*common, root / (test + '.cc'), *objects, hdr, '-lz', '-o', scratch / test])
            dest = root / (test + '-directed'); dest.mkdir()
            run(test + '-directed', [scratch / test, dest])
            run(test + '-accounting', [sys.executable, '-B', root / output_test, dest])
        # Closed-loop users share Metrics; retain their existing regression gate.
        run('link-phase-test', [*common, root / 'source/test_phase_driver.cc', *objects, hdr, '-lz',
                                '-o', scratch / 'test_phase_driver'])
        (root / 'phase-directed').mkdir()
        run('phase-directed-tests', [scratch / 'test_phase_driver', root / 'phase-directed'])
        run('phase-directed-accounting', [sys.executable, '-B', root / 'test_phase_output.py', root / 'phase-directed'])
        # Calibrate only between measured runs. These synthetic fake-engine
        # checks qualify the generator, not content correctness or DB speed.
        if calibrations is None:
            calibrations = [(f'{model}-{profile}', ['--calibrate-variable', model, profile, str(rate)])
                for model in ('uniform-mean120', 'long-tail-mean120')
                for profile, rate in (('C', 1200000), ('M1', 900000))]
        headroom = []
        for label, args in calibrations:
            dest = root / ('headroom-' + label); dest.mkdir()
            run(dest.name, [scratch / (profile_driver_test or 'test_offered_driver'), dest, *args])
            events = [json.loads(s) for s in (dest / 'calibration.jsonl').read_text().splitlines()]
            final = next(e for e in events if e['event'] == 'offered_final')['slots'][0]['ops']
            assert next(e for e in events if e['event'] == 'offered_complete')['valid']
            assert all(m['rejected'] == 0 and m['producer_lag']['p99_us'] <= 100 for m in final.values()), dest
            headroom.append(dict(profile=label, args=args, gate='PASS'))
        for item in planned:
            if item['label'].startswith('link-'):
                run(item['label'], item['argv'])
        result = dict(state='BUILT_DIRECTED_QUALIFIED_NATIVE_REQUIRED', prior=str(prior.PRIOR),
            engine_changes='none; exact qualified native libraries and adapter objects reused',
            native_libraries=old['native_libraries'], generator_headroom=headroom,
            common_objects={str(p): prior.support.digest(p) for p in objects},
            binaries={p.name: prior.support.digest(p) for p in (root / 'bin').iterdir()})
        (root / 'build-result.json').write_text(json.dumps(result, indent=2) + '\n')
        prior.base.freeze(root, manifest, sorted(p for p in root.rglob('*') if p.is_file()))
        print(json.dumps(result, indent=2), flush=True)


if __name__ == '__main__':
    build(pathlib.Path(sys.argv[1]).resolve())
