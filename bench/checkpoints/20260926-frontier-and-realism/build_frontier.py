#!/usr/bin/env python3
"""Adapter-only cache-study build, strictly after the tracked worker queue."""
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE / 'build_phases.py').exists():
    sys.path.insert(0, str(HERE.parent / '20260925-f-and-transitions'))
import build_phases as support
import transition_campaign as base
import rocks_cache_config

PRIOR = pathlib.Path('/home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/build')
WORKERS = pathlib.Path('/home/ubuntu/axiom-offered-workers.20260926.qkfq2w78')


def worker_completion():
    state = json.loads((WORKERS / 'status.json').read_text())
    assert state['state'] == 'WORKER_SWEEP_COMPLETE', 'worker sweep still owns measurements'
    base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=WORKERS)
    reports = json.loads((WORKERS / 'comparison.json').read_text())
    assert len(reports) == 18
    for report in reports:
        base.completed(pathlib.Path(report['root']))
        assert all(p['generator_qualified'] for p in report['phases'])
    return reports


def commands(root, scratch):
    """Rewrite only new source/object/output locations; retain all link inputs."""
    selected = {'compile-rocks-adapter', 'link-rocks', 'link-native-rocks'}
    result = []
    for item in json.loads((PRIOR / 'commands.json').read_text()):
        if item['label'] not in selected:
            continue
        argv = []
        for arg in item['argv']:
            if arg == '/mnt/nvme1/axiom-phase-build.ur3cy6fe/rocks-adapter.o':
                arg = str(scratch / 'rocks-adapter.o')
            elif str(PRIOR / 'source') in arg:
                arg = arg.replace(str(PRIOR / 'source'), str(root / 'source'))
            elif arg.startswith(str(PRIOR / 'bin') + '/'):
                arg = str(root / 'bin' / pathlib.Path(arg).name)
            argv.append(arg)
        result.append(dict(label=item['label'], argv=argv))
    assert [x['label'] for x in result] == ['compile-rocks-adapter', 'link-rocks', 'link-native-rocks']
    return result


def build(root):
    worker_completion()
    support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        worker_completion()
        support.no_measurement()
        assert not root.exists() and root.parent == pathlib.Path('/home/ubuntu'), 'fresh durable build root'
        assert shutil.disk_usage(root.parent).free >= 1024 * 2**20, 'durable build headroom'
        base.command('sha256sum', '--check', '--quiet', 'offered-build.sha256', cwd=PRIOR)
        old = json.loads((PRIOR / 'build-result.json').read_text())
        # Original common-driver objects and engine library are reused exactly.
        for path, digest in old['common_objects'].items():
            assert support.digest(pathlib.Path(path)) == digest, path
        root.mkdir()
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-cache-frontier-build.', dir='/mnt/nvme1'))
        (root / 'scratch.json').write_text(json.dumps({'path': str(scratch), 'disposable': True}, indent=2))
        for name in ('build_frontier.py', 'rocks_cache_config.py', 'test_rocks_cache_shards.cc', 'DECISION.md'):
            shutil.copy2(HERE / name, root / name)
        shutil.copytree(PRIOR / 'source', root / 'source')
        source = root / 'source/rocksdb/rocksdb_db.cc'
        source.write_text(rocks_cache_config.transform(source.read_text()))
        (root / 'bin').mkdir()
        for name, digest in old['binaries'].items():
            if name in ('rocks', 'native-rocks'):
                continue
            assert support.digest(PRIOR / 'bin' / name) == digest
            os.link(PRIOR / 'bin' / name, root / 'bin' / name)
        planned = commands(root, scratch)
        inputs = {}
        for item in planned:
            for arg in item['argv']:
                p = pathlib.Path(arg)
                if arg.startswith('/') and p.is_file() and p.suffix in ('.o', '.a'):
                    inputs[arg] = support.digest(p)
                    if arg in old['native_libraries']:
                        assert inputs[arg] == old['native_libraries'][arg], arg
        log = []
        def run(label, argv):
            log.append(dict(label=label, argv=list(map(str, argv))))
            (root / 'commands.json').write_text(json.dumps(log, indent=2))
            with (root / (label + '.log')).open('x') as out:
                subprocess.run(list(map(str, argv)), stdout=out, stderr=subprocess.STDOUT, check=True)
        for item in planned:
            run(item['label'], item['argv'])
        # Link the focused option/parser gate against the same adapter/library.
        compile_args = planned[0]['argv'][:planned[0]['argv'].index('-c')]
        run('compile-cache-shard-test', [*compile_args, '-c', root / 'test_rocks_cache_shards.cc',
                                       '-o', scratch / 'cache-shard-test.o'])
        link_args = planned[2]['argv']
        test_link = [str(scratch / 'cache-shard-test.o') if x.endswith('/test-phase-native.o') else
                     str(scratch / 'test-cache-shards') if x == str(root / 'bin/native-rocks') else x
                     for x in link_args]
        run('link-cache-shard-test', test_link)
        run('cache-shard-tests', [scratch / 'test-cache-shards'])
        assert all(support.digest(pathlib.Path(p)) == h for p, h in inputs.items())
        result = dict(state='BUILT_OPTIONS_QUALIFIED_NATIVE_RUNS_REQUIRED',
            prior_build=str(PRIOR), worker_predecessor=str(WORKERS),
            source_overlay_base_sha256=rocks_cache_config.BASE_SHA256,
            cache_shard_option_gate='PASS', common_objects=old['common_objects'],
            unchanged_link_inputs=inputs, native_libraries=old['native_libraries'],
            binaries={p.name: support.digest(p) for p in (root / 'bin').iterdir()},
            engine_changes='none; Rocks adapter exposes explicit cache sharding; default0 unchanged')
        (root / 'build-result.json').write_text(json.dumps(result, indent=2) + '\n')
        base.freeze(root, 'frontier-build.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
        print(json.dumps(result, indent=2), flush=True)


if __name__ == '__main__':
    build(pathlib.Path(sys.argv[1]).resolve())
