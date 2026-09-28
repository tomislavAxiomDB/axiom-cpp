#!/usr/bin/env python3
"""Build and qualify the opt-in bounded-tail policy with no measured competitor."""
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import tempfile

import build_phases
import transition_campaign as base
import validate_phases

REPO = build_phases.REPO
REFERENCE = pathlib.Path('/home/ubuntu/axiom-moving-locality.20260925.0kljrx8r')
TINY = 'C:6000,C:6000,C:6000'


def properties(path):
    return dict(x.split('=', 1) for x in path.read_text().splitlines()
                if '=' in x and not x.lstrip().startswith('#'))


def run_clients(props):
    # Match ycsbc.cc: the phase-specific count overrides the common default.
    clients = int(props.get('runthreadcount', props.get('threadcount', '1')))
    if clients <= 0:
        raise ValueError('workload clients must be positive')
    return clients


def source_hashes():
    names = subprocess.check_output(['git', 'ls-files', '-z', '--cached', '--others',
        '--exclude-standard', 'CMakeLists.txt', 'include', 'src', 'lib', 'tests',
        'tools', 'third_party/YCSB-cpp'], cwd=REPO).decode().split('\0')
    return {p: build_phases.digest(REPO / p) for p in sorted(set(names))
            if p and (REPO / p).is_file()}


def qualify(root):
    """Caller holds the exclusive benchmark lock and has verified predecessor."""
    build_phases.no_measurement()
    expected = json.loads((root / 'source-hashes.json').read_text())
    assert source_hashes() == expected, 'source changed since queue was frozen'
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-idle-tail-build.', dir='/mnt/nvme1'))
    build = scratch / 'build'
    base.publish(root, 'BUILDING', scratch=str(scratch), build=str(build))
    (root / 'build-identity.json').write_text(json.dumps(dict(scratch=str(scratch), build=str(build)), indent=2))
    bundle = root / 'bundle'
    (bundle / 'bin').mkdir(parents=True)
    outdir = bundle / 'qualification'
    outdir.mkdir()
    commands = []
    env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_')
           and k not in ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
    env.update(TMPDIR=str(scratch), AXIOM_PRETERMINAL_FOLD='1', TZ='UTC', LC_ALL='C')

    def run(label, argv, cwd=None, run_env=None):
        commands.append(dict(label=label, argv=list(map(str, argv)), cwd=str(cwd or REPO)))
        (root / 'commands.json').write_text(json.dumps(commands, indent=2))
        with (root / (label + '.log')).open('x') as output:
            subprocess.run(list(map(str, argv)), cwd=cwd or REPO, env=run_env or env,
                           stdout=output, stderr=subprocess.STDOUT, check=True)

    cmake = ['cmake', '-S', REPO / 'third_party/YCSB-cpp', '-B', build,
             '-DBIND_AXIOM=ON', '-DBUILD_TESTING=ON', '-DFETCHCONTENT_FULLY_DISCONNECTED=ON']
    for name in ('ABSEIL', 'NLOHMANN_JSON', 'XXHASH', 'ZSTD'):
        cmake.append('-DFETCHCONTENT_SOURCE_DIR_' + name +
                     '=/home/ubuntu/axiom-cpp/build/_deps/' + name.lower() + '-src')
    run('runner-gates', ['python3', '-B', root / 'test_idle_tail_campaign.py'])
    run('configure', cmake)
    prior = REPO / 'bench/checkpoints/20260925-close-admission/qualified-close-attempt2-gates.log'
    names = set(re.findall(r'Test\s+#\d+:\s+(\S+)\s+\.+\s+Passed', prior.read_text()))
    assert len(names) == 53
    names.update(('trl_reachable_incoming', 'trl_reachable_database', 'trl_memory_geometry',
                  'trl_fresh_incoming', 'memtable_budget', 'shared_page_cache',
                  'shared_pipeline_cache', 'shared_pipeline_cache_wal',
                  'shared_pipeline_cache_coflush', 'shared_pipeline_cache_fused',
                  'shared_pipeline_cache_idle_crash', 'shared_pipeline_cache_idle_crash_wal',
                  'shared_pipeline_cache_retain', 'shared_pipeline_cache_retain_wal',
                  'shared_pipeline_cache_retain_coflush', 'shared_pipeline_cache_retain_fused'))
    registered = dict(re.findall(r'^add_test\((\S+) "([^"]+)"',
        (build / 'axiom-build/CTestTestfile.cmake').read_text(), re.M))
    assert names <= registered.keys(), names - registered.keys()
    targets = sorted({pathlib.Path(registered[n]).name for n in names})
    run('build', ['cmake', '--build', build, '--target', 'ycsb', *targets, '--parallel', '8'])
    base.publish(root, 'DIRECTED_TESTS', tests=sorted(names), build=str(build))
    run('focused', ['ctest', '--output-on-failure', '--timeout', '180', '-R',
                   '^(shared_page_cache|shared_pipeline_cache.*|memtable_budget)$'], build / 'axiom-build')
    run('regression', ['ctest', '--output-on-failure', '--timeout', '180', '-j', '2',
                       '-R', '^(' + '|'.join(sorted(names)) + ')$'], build / 'axiom-build')

    # Same native content/overwrite/scan/reopen gate, linked to the new adapter
    # and library; never mix old DatabaseConfig ABI with the candidate engine.
    flags = []
    for line in (build / 'CMakeFiles/ycsb.dir/flags.make').read_text().splitlines():
        if line.startswith(('CXX_FLAGS = ', 'CXX_DEFINES = ', 'CXX_INCLUDES = ')):
            flags.extend(shlex.split(line.split(' = ', 1)[1]))
    native_obj = scratch / 'native-content.o'
    run('native-content-compile', ['/usr/bin/c++', *flags, '-c', root / 'test_phase_native.cc', '-o', native_obj])
    objects = sorted(p for p in (build / 'CMakeFiles/ycsb.dir').rglob('*.o')
                     if p.name != 'ycsbc.cc.o')
    link = shlex.split((build / 'CMakeFiles/ycsb.dir/link.txt').read_text())
    libs = link[link.index('-o') + 2:]
    native = bundle / 'bin/native-axiom'
    run('native-content-link', ['/usr/bin/c++', '-pthread', *objects, native_obj, '-o', native, *libs], build)
    shutil.copy2(build / 'ycsb', bundle / 'bin/axiom')
    # Preserve the exact native library on durable root, not just scratch.
    shutil.copy2(build / 'axiom-build/libaxiom_core.a', bundle / 'libaxiom_core.a')
    gates = {}
    profile_env = dict(env)
    profile_env.update(properties(REFERENCE / 'runs/axiom-on-0kljrx8r/environment.txt'))
    base.publish(root, 'NATIVE_QUALIFICATION', records=10000000, schedule=TINY)
    for mode in ('content', 'phases'):
        dest = outdir / mode
        dest.mkdir()
        p = properties(REFERENCE / 'bundle/qualification' / ('axiom-on-' + mode) / 'properties.txt')
        p.update({'axiom.page_cache_idle_tail_policy': 'retain-bounded',
                  'axiom.dbpath': str(scratch / ('native-' + mode)),
                  'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
                  'axiom.routing_samples_path': str(dest / 'routing-samples.tsv'),
                  'phase.output': str(dest / 'phases.jsonl'), 'phase.schedule': TINY})
        config = dest / 'properties.txt'
        config.write_text(''.join(f'{k}={v}\n' for k, v in sorted(p.items())))
        argv = ([native, 'axiom', config] if mode == 'content' else
                [bundle / 'bin/axiom', '-db', 'axiom', '-P', config, '-load', '-run'])
        run('native-' + mode, argv, run_env=profile_env)
        log = (root / ('native-' + mode + '.log')).read_text()
        assert 'idle_tail_policy=retain-bounded' in log, 'candidate policy not active'
        if mode == 'content':
            assert 'PASS native values, overwrites, scans, EOF, preparation and clean reopen' in log
        else:
            metrics = validate_phases.check_metrics(dest / 'phases.jsonl', 10000000, TINY, run_clients(p))
            metrics['native'] = validate_phases.check_native(log, 'axiom', False, True, metrics)
            assert '[pipeline-cache] idle-write-tail retained reservation_bytes=' in log
            (dest / 'summary.json').write_text(json.dumps(metrics, indent=2))
        gates[mode] = dict(validation='PASS', records=int(p['recordcount']))
    assert source_hashes() == expected, 'source changed during qualification'
    result = dict(state='QUALIFIED', gates=gates, tests=sorted(names), build=str(build),
                  idle_tail_policy='retain-bounded', legacy_default='drain',
                  record_cache_implemented=False, live_reservation_shrink_implemented=False)
    (bundle / 'qualification-result.json').write_text(json.dumps(result, indent=2))
    (bundle / 'build-result.json').write_text(json.dumps(dict(
        state='QUALIFIED', binaries={'axiom': build_phases.digest(bundle / 'bin/axiom')},
        native_core_sha256=build_phases.digest(bundle / 'libaxiom_core.a')), indent=2))
    base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
    return bundle
