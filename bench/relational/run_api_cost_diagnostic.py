#!/usr/bin/env python3
"""Build a boundary-counting fixture against the sealed, measured implementation.

This is not a performance benchmark. It never opens a representative database
or a raw device, and it refuses to reuse an existing output/scratch directory.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--scratch', type=Path, required=True)
    parser.add_argument('--implementation', choices=('original', 'compact', 'read-reuse', 'read-cache'), default='original')
    args = parser.parse_args()
    output, scratch = args.output.resolve(), args.scratch.resolve()
    if output.exists() or scratch.exists():
        raise RuntimeError('Refusing to reuse an existing evidence or scratch directory')
    if not scratch.is_relative_to('/mnt/nvme1'):
        raise RuntimeError('Scratch must be a fresh /mnt/nvme1 namespace')
    if os.environ.get('MALLOC_ARENA_MAX') != '16':
        raise RuntimeError('MALLOC_ARENA_MAX=16 is required')
    lock = open('/mnt/nvme1/.axiom-benchmark.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    output.mkdir(parents=True)
    scratch.mkdir(parents=True)
    status = {'state': 'RUNNING', 'scope': 'correctness-fixture boundary counts; no throughput claim',
              'pid': os.getpid(), 'start_ticks': int(Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19]),
              'invocation_id': os.environ.get('INVOCATION_ID'), 'steps': [], 'inputs': {}}

    def record():
        status['updated_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        temp = output / 'status.tmp'
        temp.write_text(json.dumps(status, indent=2) + '\n')
        temp.replace(output / 'status.json')

    def run(name, command, cwd=None):
        step = {'name': name, 'argv': list(map(str, command)), 'cwd': str(cwd) if cwd else None}
        status['steps'].append(step)
        status['phase'] = name
        record()
        with (output / (name + '.stdout')).open('w') as stdout, (output / (name + '.stderr')).open('w') as stderr:
            child = subprocess.Popen(step['argv'], cwd=cwd, stdout=stdout, stderr=stderr)
            step['pid'] = child.pid
            step['start_ticks'] = int(Path(f'/proc/{child.pid}/stat').read_text().rsplit(')', 1)[1].split()[19])
            record()
            step['returncode'] = child.wait()
        record()
        if step['returncode']:
            raise RuntimeError(f'{name} failed; see archived stderr')

    record()
    try:
        original_campaign = Path('/mnt/ebs-archive/axiom-relational-layer.20261027')
        reuse = args.implementation in ('read-reuse', 'read-cache')
        compact = args.implementation != 'original'
        campaign = Path('/mnt/ebs-archive/axiom-relational-read-cache.20261029') if args.implementation == 'read-cache' else \
            Path('/mnt/ebs-archive/axiom-relational-read-reuse.20261029') if reuse else \
            Path('/mnt/ebs-archive/axiom-relational-compact.20261029') if compact else original_campaign
        status['implementation'] = args.implementation
        source = campaign / 'source'
        seal_path = campaign / 'seal.json'
        seal = json.loads(seal_path.read_text())['files']
        status['inputs'][str(seal_path)] = sha(seal_path)
        for name in ('src/relational.cpp', 'src/relational_codec.cpp', 'src/relational_codec.h',
                     'include/axiom/relational.h', 'include/axiom/transaction.h',
                     'bench/relational/order_comparison.cpp', 'bench/relational/order_engines.h',
                     'bench/relational/order_model.h', 'bench/workloads/relational_operations.h',
                     'bench/workloads/relational_model.h', 'bench/workloads/semantic_engine.h'):
            path = source / name
            actual = sha(path)
            if seal[str(path)] != actual:
                raise RuntimeError('Sealed source hash mismatch: ' + name)
            status['inputs'][str(path)] = actual
        build = Path('/mnt/nvme1') / campaign.name / 'build-performance' if compact else \
            Path('/mnt/nvme1/axiom-page-checksums.20261027/build-workloads')
        core = build / 'engine/libaxiom_core.a'
        expected = '329ebefb5788a2cda59e03d0775bf7a2308f94798d6e8ba43fb1fde22f0b74ef'
        if compact:
            completion = campaign / ('build-performance-status.json' if reuse else 'representative-axiom-r1/run-status.json')
            accepted = campaign / 'bin/order_comparison'
            if json.loads(completion.read_text())['state'] != 'PASS' or sha(accepted) != seal[str(accepted)]:
                raise RuntimeError('Compact representative run or sealed binary is not qualified')
            status['inputs'][str(completion)] = sha(completion)
            status['inputs'][str(accepted)] = sha(accepted)
            # Re-link the exact representative objects and libraries. This
            # certifies the reused native archive against the measured binary.
            recipe = build / 'CMakeFiles/order_comparison.dir/link.txt'
            command = shlex.split(recipe.read_text())
            proof = output / 'relinked_order_comparison'
            command[command.index('-o') + 1] = str(proof)
            run('verify-native-build', command, build)
            if sha(proof) != sha(accepted):
                raise RuntimeError('Reused native build does not reproduce the measured binary')
            status['inputs'][str(recipe)] = sha(recipe)
            expected = sha(core)
        if sha(core) != expected:
            raise RuntimeError('Historical native core archive hash mismatch')
        status['inputs'][str(core)] = expected
        harness = Path(__file__).with_name('api_cost_diagnostic.cpp').resolve()
        shutil.copy2(harness, output / harness.name)
        deps = Path('/home/ubuntu/axiom-cpp/build/_deps')
        pg = Path('/mnt/nvme1/axiom-relational-layer.20261027/dependencies/sysroot/usr')
        includes = [source / 'include', source / 'src', source / 'lib/rinne/include',
                    deps / 'xxhash-src', deps / 'zstd-src/lib', deps / 'abseil-src',
                    deps / 'nlohmann_json-src/include', pg / 'include/postgresql']
        flags = ['-O3', '-DNDEBUG', '-fno-omit-frame-pointer', '-g', '-march=native', '-std=gnu++17',
                 '-DAXIOM_INSTRUMENT=0', '-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10']
        if reuse:
            flags += ['-DAXIOM_STRICT_INSERT_DIAGNOSTIC=1']
        if args.implementation == 'read-cache':
            flags += ['-DAXIOM_READ_CACHE_DIAGNOSTIC=1']
        flags += ['-I' + str(path) for path in includes]
        flags += ['-DAXIOM_SEALED_ORDER_COMPARISON="' + str(source / 'bench/relational/order_comparison.cpp') + '"']
        objects = []
        for path in (source / 'src/relational.cpp', source / 'src/relational_codec.cpp', output / harness.name):
            status['inputs'][str(path)] = sha(path)
            obj = scratch / (path.stem + '.o')
            run('compile-' + path.stem, ['/usr/bin/c++', *flags, '-c', path, '-o', obj])
            objects.append(obj)
        undefined = subprocess.check_output(['nm', '--undefined-only', str(objects[-1])], text=True)
        wraps = sorted({line.split()[-1][7:] for line in undefined.splitlines()
                        if line.split() and line.split()[-1].startswith('__real_')})
        if not wraps:
            raise RuntimeError('No native boundary wrappers found')
        status['wrapped_symbols'] = wraps
        recipe = build / ('CMakeFiles/order_comparison.dir/link.txt' if compact else
                          'CMakeFiles/axiom-relational-mixed.dir/link.txt')
        status['inputs'][str(recipe)] = sha(recipe)
        tokens = shlex.split(recipe.read_text())
        libraries = tokens[tokens.index('engine/libaxiom_core.a'):]
        binary = output / 'api_cost_diagnostic'
        run('link', ['/usr/bin/c++', *map(str, objects), '-o', binary,
                     *['-Wl,--wrap=' + symbol for symbol in wraps], *libraries,
                     '-L' + str(pg / 'lib/x86_64-linux-gnu'), '-lpq',
                     '-Wl,-rpath,' + str(pg / 'lib/x86_64-linux-gnu')], build)
        status['binary_sha256'] = sha(binary)
        fixture = original_campaign / 'qualification/orders-performance-fixture-1'
        mixed = fixture / 'mixed.json'
        profile = Path('/mnt/ebs-archive/axiom-page-checksums.20261027/tx/snapshot_production_profile.json')
        plans = []
        for engine in ('legacy', 'axiom'):
            original = fixture / (engine + '-plan.json')
            status['inputs'][str(original)] = sha(original)
            plan = json.loads(original.read_text())
            if plan['profile'] != 'correctness-fixture':
                raise RuntimeError('Refusing representative database creation')
            plan['mixed_profile'] = str(mixed)
            plan['engine_profile'] = str(profile)
            plan['axiom_path'] = str(scratch / (engine + '-db'))
            archived_events = fixture / (engine + '.jsonl')
            status['inputs'][str(archived_events)] = sha(archived_events)
            with archived_events.open() as events:
                plan['expected_effective_config'] = next(
                    row['axiom_effective'] for row in map(json.loads, events)
                    if row.get('event') == 'config')
            path = output / (engine + '-plan.json')
            path.write_text(json.dumps(plan, indent=2) + '\n')
            plans.append(path)
        for path in (mixed, profile):
            status['inputs'][str(path)] = sha(path)
        run('fixture', [binary, *plans, output / 'counts.json'])
        result = json.loads((output / 'counts.json').read_text())
        if result.get('status') != 'PASS':
            raise RuntimeError('Fixture did not certify paired equality')
        status['state'] = 'PASS'
    except BaseException as error:
        status['state'] = 'FAIL'
        status['error'] = str(error)
        raise
    finally:
        record()


if __name__ == '__main__':
    main()
