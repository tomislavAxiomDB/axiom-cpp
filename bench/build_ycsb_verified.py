#!/usr/bin/env python3
"""Build YCSB, its raw-pool formatter and both libraries from one source tree.

Every output directory is new. No previously compiled Axiom object or archive is
accepted. The manifest seals the source, compilation settings, consumed link
inputs and output binaries; ``verify(output)`` is the runner's preflight.
The final formatter-manifest.json qualifies bin/axiom-storage for lifecycle resets.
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


def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def write_json(path, value):
    path = Path(path)
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')
    temporary.replace(path)


def snapshot(source):
    """Hash actual files, including uncommitted edits in a frozen source copy."""
    source = Path(source).resolve()
    if (source / '.git').exists():
        names = subprocess.check_output(
            ['git', '-C', str(source), 'ls-files', '-c', '-o', '--exclude-standard', '-z']
        ).decode().split('\0')
        paths = [source / name for name in set(names) if name]
    else:
        paths = list(source.rglob('*'))
    return {str(p.relative_to(source)): digest(p) for p in sorted(paths)
            if p.is_file() and '.git' not in p.relative_to(source).parts
            and '__pycache__' not in p.relative_to(source).parts}


def cache_values(path):
    values = {}
    for line in Path(path).read_text().splitlines():
        if line and not line.startswith(('#', '//')) and ':' in line and '=' in line:
            name_type, value = line.split('=', 1)
            name, kind = name_type.split(':', 1)
            if kind != 'INTERNAL':
                values[name] = value
    return values


def compile_flags(path):
    return {key.strip(): shlex.split(value) for line in Path(path).read_text().splitlines()
            if line.startswith('CXX_') and ' = ' in line
            for key, value in [line.split(' = ', 1)]}


def reference_profile(reference):
    values = cache_values(reference / 'CMakeCache.txt')
    names = ('AXIOM_TRLMAP_MALLOC_ENTRIES', 'AXIOM_USE_JEMALLOC',
             'AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2', 'BIND_AXIOM', 'CMAKE_BUILD_TYPE',
             'CMAKE_C_COMPILER', 'CMAKE_CXX_COMPILER', 'CMAKE_C_FLAGS',
             'CMAKE_CXX_FLAGS', 'CMAKE_C_FLAGS_RELEASE', 'CMAKE_CXX_FLAGS_RELEASE')
    profile = {name: values[name] for name in names}
    profile.update({k: v for k, v in values.items() if k.startswith(('BIND_', 'WITH_'))})
    if profile['BIND_AXIOM'] != 'ON' or profile['CMAKE_BUILD_TYPE'] != 'Release':
        raise ValueError('reference must be the validated Axiom Release build')
    return values, profile


def verify_archive_paths(argv, build, cwd=None):
    """Reject precisely the stale-library substitution that invalidated the run."""
    build = Path(build).resolve()
    cwd = Path(cwd).resolve() if cwd is not None else build
    expected = {'libaxiom_core.a': build / 'axiom-build/libaxiom_core.a',
                'librinne_rt.a': build / 'axiom-build/lib/rinne/librinne_rt.a'}
    found = {name: [] for name in expected}
    for arg in argv:
        name = Path(arg).name
        if name in expected:
            p = Path(arg)
            found[name].append((p if p.is_absolute() else cwd / p).resolve())
    for name, path in expected.items():
        if found[name] != [path]:
            raise ValueError(f'{name} must come exactly once from this build: {found[name]}')
    return expected


def verify(output):
    """Return a PASS manifest only if source and all sealed artifacts still match."""
    output = Path(output).resolve()
    manifest = json.loads((output / 'build-manifest.json').read_text())
    if manifest.get('state') != 'PASS' or manifest.get('schema') != 1:
        raise ValueError('build has no completed verified manifest')
    archives = verify_archive_paths(manifest['link_argv'], manifest['build_directory'])
    sealed_paths = {Path(item['path']).resolve() for item in manifest['artifacts'].values()}
    if not set(archives.values()).issubset(sealed_paths):
        raise ValueError('both engine archives must be sealed artifacts')
    if 'formatter' in manifest:
        formatter = manifest['formatter']
        verify_archive_paths(formatter['argv'], manifest['build_directory'], formatter['cwd'])
        for item in [formatter['binary'], formatter['source'], *formatter['inputs']]:
            if item not in manifest['artifacts'].values():
                raise ValueError('formatter input or binary is not sealed: ' + item['path'])
    for name, item in manifest['artifacts'].items():
        if digest(item['path']) != item['sha256']:
            raise ValueError(f'build artifact changed: {name}')
    source_files = json.loads(Path(manifest['source_manifest']).read_text())
    if snapshot(manifest['source_directory']) != source_files:
        raise ValueError('build source changed after qualification')
    for name, item in manifest['binaries'].items():
        if item != manifest['artifacts']['binary:' + name]:
            raise ValueError(f'binary is not a sealed artifact: {name}')
    return manifest


def emit_formatter_manifest(output):
    """Bind the formatter to the finalized parent without a circular hash."""
    output = Path(output).resolve()
    parent = verify(output)
    parent_path = output / 'build-manifest.json'
    result = {'schema': 1, 'state': 'PASS',
              'parent_build_manifest': {'path': str(parent_path), 'sha256': digest(parent_path)},
              **parent['formatter']}
    write_json(output / 'formatter-manifest.json', result)
    return result


def build(args):
    source, output, reference = (Path(x).resolve() for x in
                                 (args.source, args.output, args.reference_build))
    if output.is_relative_to(source) or source.is_relative_to(output):
        raise ValueError('source and build output must be separate directories')
    values, profile = reference_profile(reference)
    old_source = Path(values['AXIOM_ROOT']).resolve()
    # The shared harness remains the accepted benchmark. Engine and adapter changes
    # are allowed; changing the workload implementation is not a build repair.
    for part in ('core', 'HdrHistogram_c'):
        if snapshot(source / 'third_party/YCSB-cpp' / part) != snapshot(old_source / 'third_party/YCSB-cpp' / part):
            raise ValueError(f'shared YCSB harness changed: {part}')
    cmake_args = []
    for line in Path(args.cmake_args_file).read_text().splitlines():
        line = line.strip()
        if line.startswith('-DFETCHCONTENT_SOURCE_DIR_'):
            cmake_args.append(line)
    output.mkdir(parents=True, exist_ok=False)
    (output / 'bin').mkdir()
    build_dir = output / 'cmake'
    before = snapshot(source)
    write_json(output / 'source-manifest.json', before)
    manifest = {'schema': 1, 'state': 'BUILDING', 'started_utc': utc(),
                'source_directory': str(source), 'source_manifest': str(output / 'source-manifest.json'),
                'build_directory': str(build_dir), 'reference_build': str(reference),
                'profile': profile, 'stages': {}, 'artifacts': {}, 'binaries': {}}
    if (source / '.git').exists():
        manifest['source_commit'] = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
        manifest['source_status'] = subprocess.check_output(['git', '-C', str(source), 'status', '--short'], text=True)
    else:
        manifest['source_commit'] = None
    def save():
        write_json(output / 'build-manifest.json', manifest)
    def run(name, argv, cwd):
        argv = list(map(str, argv))
        stage = {'argv': argv, 'cwd': str(cwd), 'started_utc': utc()}
        manifest['stages'][name] = stage
        save()
        with (output / (name + '.log')).open('x') as log:
            stage['returncode'] = subprocess.run(argv, cwd=cwd, stdout=log, stderr=subprocess.STDOUT).returncode
        stage['finished_utc'] = utc()
        save()
        if stage['returncode']:
            raise RuntimeError(f'{name} failed: see {output / (name + ".log")}')
    def seal(name, path):
        path = Path(path).resolve()
        item = {'path': str(path), 'sha256': digest(path)}
        manifest['artifacts'][name] = item
        return item
    save()
    try:
        configure = ['cmake', '-S', source / 'third_party/YCSB-cpp', '-B', build_dir,
                     '-G', 'Unix Makefiles', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
                     '-DAXIOM_ROOT=' + str(source)]
        configure += ['-D' + k + '=' + v for k, v in profile.items()]
        configure += cmake_args
        run('configure', configure, source)
        actual = cache_values(build_dir / 'CMakeCache.txt')
        if {k: actual.get(k) for k in profile} != profile:
            raise ValueError('configured profile differs from the reference')
        for target in ('CMakeFiles/ycsb.dir', 'axiom-build/CMakeFiles/axiom_core.dir',
                       'axiom-build/lib/rinne/CMakeFiles/rinne_rt.dir'):
            old_flags = compile_flags(reference / target / 'flags.make')
            new_flags = compile_flags(build_dir / target / 'flags.make')
            for key in ('CXX_DEFINES', 'CXX_FLAGS'):
                if old_flags[key] != new_flags[key]:
                    raise ValueError(f'compiler flags differ from reference: {target} {key}: {old_flags[key]} != {new_flags[key]}')
        run('compile', ['cmake', '--build', build_dir, '--parallel', str(args.jobs),
                        '--target', 'ycsb', 'axiom-storage'], source)
        link = shlex.split((build_dir / 'CMakeFiles/ycsb.dir/link.txt').read_text())
        verify_archive_paths(link, build_dir)
        manifest['link_argv'] = link
        shutil.copy2(build_dir / 'ycsb', output / 'bin/ycsb')
        manifest['binaries']['ycsb'] = seal('binary:ycsb', output / 'bin/ycsb')
        # Record every explicit object, archive and shared-library input, with its
        # resolved path. All engine inputs must be from the new CMake build above.
        for arg in link[1:]:
            if not arg.startswith('-') and (arg.endswith(('.o', '.a', '.so')) or '.so.' in arg):
                p = Path(arg)
                seal('link:' + arg, p if p.is_absolute() else build_dir / p)
        formatter_cwd = build_dir / 'axiom-build'
        formatter_target = formatter_cwd / 'CMakeFiles/axiom-storage.dir'
        formatter_link = shlex.split((formatter_target / 'link.txt').read_text())
        verify_archive_paths(formatter_link, build_dir, formatter_cwd)
        shutil.copy2(formatter_cwd / 'axiom-storage', output / 'bin/axiom-storage')
        formatter_binary = seal('binary:axiom-storage', output / 'bin/axiom-storage')
        manifest['binaries']['axiom-storage'] = formatter_binary
        formatter_inputs = []
        for arg in formatter_link[1:]:
            if not arg.startswith('-') and (arg.endswith(('.o', '.a', '.so')) or '.so.' in arg):
                p = Path(arg)
                formatter_inputs.append(seal('formatter-link:' + arg,
                    p if p.is_absolute() else formatter_cwd / p))
        for name in ('flags.make', 'link.txt'):
            formatter_inputs.append(seal('formatter-metadata:' + name, formatter_target / name))
        manifest['formatter'] = {
            'binary': formatter_binary,
            'source': seal('formatter-source', source / 'tools/storage_admin.cpp'),
            'inputs': formatter_inputs, 'argv': formatter_link, 'cwd': str(formatter_cwd)}
        if args.namespace_helper_source:
            helper = Path(args.namespace_helper_source).resolve()
            flags = compile_flags(build_dir / 'CMakeFiles/ycsb.dir/flags.make')
            libraries = link[next(i for i, arg in enumerate(link) if Path(arg).name == 'libaxiom_core.a'):]
            run('namespace-delete', [link[0], *flags['CXX_DEFINES'], *flags['CXX_INCLUDES'],
                                    *flags['CXX_FLAGS'], helper, '-o', output / 'bin/namespace-delete',
                                    *libraries], build_dir)
            seal('namespace-helper-source', helper)
            manifest['binaries']['namespace-delete'] = seal('binary:namespace-delete', output / 'bin/namespace-delete')
        if snapshot(source) != before:
            raise ValueError('source changed during the build')
        for p in (output / 'source-manifest.json', build_dir / 'CMakeCache.txt',
                  build_dir / 'compile_commands.json', build_dir / 'CMakeFiles/ycsb.dir/link.txt'):
            seal('metadata:' + p.name, p)
        for compiler in ('CMAKE_C_COMPILER', 'CMAKE_CXX_COMPILER'):
            seal(compiler, profile[compiler])
            manifest[compiler + '_version'] = subprocess.check_output([profile[compiler], '--version'], text=True).splitlines()[0]
        manifest['state'] = 'PASS'
    except BaseException as error:
        manifest.update(state='FAILED', error=repr(error))
        raise
    finally:
        manifest['finished_utc'] = utc()
        save()
    try:
        emit_formatter_manifest(output)
    except BaseException as error:
        manifest.update(state='FAILED', error=repr(error), finished_utc=utc())
        save()
        raise
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--reference-build', type=Path)
    parser.add_argument('--cmake-args-file', type=Path)
    parser.add_argument('--namespace-helper-source', type=Path)
    parser.add_argument('--jobs', type=int, default=32)
    parser.add_argument('--lock', type=Path, default=Path('/mnt/nvme1/.axiom-benchmark.lock'))
    parser.add_argument('--verify-only', action='store_true')
    args = parser.parse_args()
    if args.verify_only:
        result = verify(args.output)
    else:
        if not all((args.source, args.reference_build, args.cmake_args_file)) or args.jobs < 1:
            parser.error('build requires --source, --reference-build, --cmake-args-file and positive --jobs')
        with args.lock.open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = build(args)
    print(json.dumps({'state': result['state'], 'binaries': result['binaries']}))


if __name__ == '__main__':
    main()
