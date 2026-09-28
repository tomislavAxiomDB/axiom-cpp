#!/usr/bin/env python3
"""Freeze/build the shared offered-load driver against qualified engine libraries."""
import fcntl
import json
import pathlib
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
PREVIOUS_TOOLS = HERE.parent / '20260925-f-and-transitions'
sys.path.insert(0, str(PREVIOUS_TOOLS))
import build_phases as build
import transition_campaign as base

NATIVE = pathlib.Path('/mnt/nvme1/axiom-idle-tail-build.smbyeeh4/build')
PROOF = pathlib.Path('/home/ubuntu/axiom-idle-tail.20260926.iowxiq_w')
PREVIOUS = PROOF / 'runs/axiom-on-iowxiq-w'


def main(root):
    base.completed(PREVIOUS)
    build.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build.no_measurement()
        proof = json.loads((PROOF / 'bundle/build-result.json').read_text())
        assert proof['state'] == 'QUALIFIED'
        assert build.digest(NATIVE / 'axiom-build/libaxiom_core.a') == proof['native_core_sha256']
        assert build.digest(PROOF / 'bundle/libaxiom_core.a') == proof['native_core_sha256']
        build.OLD_BUILD = NATIVE
        build.build(root)
        shutil.copy2(__file__, root / 'build_offered.py')
        for name in ('test_offered_driver.cc', 'test_offered_schedule.cc', 'test_offered_output.py', 'DECISION.md'):
            shutil.copy2(HERE / name, root / name)
        result = json.loads((root / 'build-result.json').read_text())
        scratch = pathlib.Path(json.loads((root / 'scratch.json').read_text())['build_scratch'])
        source = root / 'source'
        common = ['/usr/bin/c++', '-O3', '-g', '-std=gnu++17', '-DHDRMEASUREMENT', '-pthread',
                  '-I' + str(source), '-I' + str(build.CORE / 'HdrHistogram_c/include')]
        commands = []
        def run(label, argv):
            commands.append({'label': label, 'argv': list(map(str, argv))})
            (root / 'offered-commands.json').write_text(json.dumps(commands, indent=2))
            with (root / (label + '.log')).open('x') as out:
                subprocess.run(list(map(str, argv)), stdout=out, stderr=subprocess.STDOUT, check=True)
        run('compile-offered-schedule', [*common, root / 'test_offered_schedule.cc', '-o', scratch / 'test_offered_schedule'])
        run('offered-scheduler-tests', [scratch / 'test_offered_schedule'])
        objects = list(result['common_objects'])
        hdr = NATIVE / 'HdrHistogram_c/src/libhdr_histogram_static.a'
        run('link-offered-test', [*common, root / 'test_offered_driver.cc', *objects, hdr, '-lz',
                                  '-o', scratch / 'test_offered_driver'])
        (root / 'offered-directed').mkdir()
        run('offered-directed-tests', [scratch / 'test_offered_driver', root / 'offered-directed'])
        run('offered-directed-accounting', ['python3', '-B', root / 'test_offered_output.py', root / 'offered-directed'])
        (root / 'generator-headroom').mkdir()
        run('generator-headroom', [scratch / 'test_offered_driver', root / 'generator-headroom', '--calibrate', '1200000'])
        events = [json.loads(s) for s in (root / 'generator-headroom/calibration.jsonl').read_text().splitlines()]
        final = next(e for e in events if e['event'] == 'offered_final')['slots'][0]['ops']['READ']
        complete = next(e for e in events if e['event'] == 'offered_complete')
        assert complete['valid'] and final['rejected'] == 0
        assert final['producer_lag']['p99_us'] <= 100, 'generator headroom failed; no engine launch'
        provenance = json.loads((root / 'native-provenance.json').read_text())
        provenance.update(axiom_qualified_campaign=str(PROOF), axiom_qualified_binary_sha256=proof['binaries']['axiom'],
                          axiom_native_core_sha256=proof['native_core_sha256'],
                          idle_tail_policy='drain default unchanged; retain-bounded remains opt-in')
        (root / 'native-provenance.json').write_text(json.dumps(provenance, indent=2) + '\n')
        result.update(offered_directed_gates='PASS', generator_headroom_rate=1200000,
                      generator_headroom_p99_us=final['producer_lag']['p99_us'])
        (root / 'build-result.json').write_text(json.dumps(result, indent=2) + '\n')
        base.freeze(root, 'offered-build.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
        print(json.dumps(result, indent=2), flush=True)


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]).resolve())
