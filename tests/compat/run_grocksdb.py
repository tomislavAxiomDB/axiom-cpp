#!/usr/bin/env python3
"""Run selected pinned Go binding cases with the exact CMake native libraries."""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile


def read_link_arguments(build):
    link = build / 'CMakeFiles/test_rocksdb_c.dir/link.txt'
    if link.exists():
        return shlex.split(link.read_text())
    # CMake File API works with Ninja as well as Makefile generators.
    replies = build / '.cmake/api/v1/reply'
    index = json.loads(sorted(replies.glob('index-*.json'))[-1].read_text())
    model = json.loads((replies / index['reply']['codemodel-v2']['jsonFile']).read_text())
    target = next(target for configuration in model['configurations'] for target in configuration['targets']
                  if target['name'] == 'test_rocksdb_c')
    detail = json.loads((replies / target['jsonFile']).read_text())
    return [argument for fragment in detail['link']['commandFragments']
            for argument in shlex.split(fragment['fragment'])]


def runtime_path_flags(arguments, index):
    """Recognize complete GNU/Clang runtime-path operands, without other flags."""
    paths = ('-rpath', '--rpath')
    dtags = ('--enable-new-dtags', '--disable-new-dtags')

    def is_runtime(value):
        return value in (*paths, *dtags) or value.startswith(tuple(p + '=' for p in paths))

    def path_operand(value):
        if not value or value.startswith('-'):
            raise RuntimeError('Incomplete CMake runtime path: expected a nonempty path operand')

    argument = arguments[index]
    if argument.startswith('-Wl,'):
        fields = argument[4:].split(',')
        if not any(is_runtime(value) for value in fields):
            return []
        consumed, field = 1, 0
        while field < len(fields):
            value = fields[field]
            if value in paths:
                field += 1
                if field < len(fields):
                    path_operand(fields[field])
                else:
                    # A split linker operand must itself be explicitly forwarded.
                    if index + 1 >= len(arguments) or not arguments[index + 1].startswith('-Wl,'):
                        raise RuntimeError('Incomplete CMake runtime path: missing -Wl,path operand')
                    operand = arguments[index + 1][4:]
                    if ',' in operand:
                        raise RuntimeError('Incomplete CMake runtime path: ambiguous split operand')
                    path_operand(operand)
                    consumed = 2
            elif value.startswith(tuple(p + '=' for p in paths)):
                path_operand(value.split('=', 1)[1])
            elif value not in dtags:
                raise RuntimeError('Unsupported CMake runtime-path linker bundle: ' + argument)
            field += 1
        return arguments[index:index + consumed]
    if argument == '-Xlinker' and index + 1 < len(arguments) and is_runtime(arguments[index + 1]):
        value = arguments[index + 1]
        if value in paths:
            if index + 3 >= len(arguments) or arguments[index + 2] != '-Xlinker':
                raise RuntimeError('Incomplete CMake runtime path: missing -Xlinker path operand')
            path_operand(arguments[index + 3])
            return arguments[index:index + 4]
        if value not in dtags:
            path_operand(value.split('=', 1)[1])
        return arguments[index:index + 2]
    return []


def cgo_link_flags(arguments):
    # Go's cmd/internal/quoted.Split accepts whole-argument quotes, with no
    # shell concatenation/unescaping. Preserve existing ordinary flag encoding.
    result = []
    for argument in arguments:
        if "'" in argument:
            if '"' in argument:
                raise RuntimeError('CGO linker argument contains both quote types and cannot be quoted')
            result.append('"' + argument + '"')
        else:
            result.append(shlex.quote(argument))
    return ' '.join(result)


def extract_flags(arguments, build):
    libraries, instrumentation, runtime = [], [], []
    index = 0
    while index < len(arguments):
        selected = runtime_path_flags(arguments, index)
        if selected:
            # Keep paths/dtags interleaved with the native libraries in their
            # original order; a later dtags option overrides an earlier one.
            libraries.extend(selected)
            index += len(selected)
            continue
        argument = arguments[index]
        index += 1
        if argument.startswith(('-fsanitize=', '-fno-sanitize=', '-fsanitize-', '-fno-sanitize-')):
            # Keep order: later -fno-sanitize/recover/trap options matter.
            instrumentation.append(argument)
        elif argument in ('-static-libasan', '-shared-libasan', '-static-libtsan',
                          '-static-libubsan', '-static-liblsan', '-static-libsan', '-shared-libsan'):
            runtime.append(argument)
        elif not argument.startswith('-') and (argument.endswith(('.a', '.so')) or '.so.' in Path(argument).name):
            path = Path(argument)
            libraries.append(str(path if path.is_absolute() else build / path))
        elif argument.startswith(('-l', '-L')):
            libraries.append(argument)
    if not any(path.endswith('/libaxiom_rocksdb_c.a') for path in libraries):
        raise RuntimeError('CMake link command does not contain the compatibility library')
    # Preserve diagnostic stack settings only for instrumented native builds.
    if instrumentation:
        instrumentation.extend(argument for argument in arguments
                               if argument in ('-fno-omit-frame-pointer', '-fomit-frame-pointer',
                                               '-fno-optimize-sibling-calls', '-foptimize-sibling-calls'))
    return libraries, instrumentation, runtime


def active_sanitizers(flags):
    active = set()
    for flag in flags:
        if flag.startswith('-fsanitize='):
            active.update(flag.split('=', 1)[1].split(','))
        elif flag.startswith('-fno-sanitize='):
            disabled = set(flag.split('=', 1)[1].split(','))
            if 'all' in disabled:
                active.clear()
            else:
                active.difference_update(disabled)
    return active


def native_compilers(build):
    cache = {}
    for line in (build / 'CMakeCache.txt').read_text().splitlines():
        if line and not line.startswith(('#', '//')) and '=' in line:
            name, value = line.split('=', 1)
            cache[name.split(':', 1)[0]] = value
    result = {}
    for language, variable in (('C', 'CC'), ('CXX', 'CXX')):
        key = 'CMAKE_' + language + '_COMPILER'
        if not cache.get(key):
            raise RuntimeError('Sanitizer cgo run requires ' + key + ' in CMakeCache.txt')
        result[variable] = shlex.join([cache[key], *shlex.split(cache.get(key + '_ARG1', ''))])
    return result


def asan_compiler_alias(env):
    """Keep the native compiler, using a same-file alias Go can identify."""
    command = shlex.split(env['CC'])
    if len(command) != 1:
        raise RuntimeError('Go -asan compiler identification requires one executable; '
                           'cannot discard recorded native compiler arguments')
    probe_env = dict(env, LANG='C', LC_ALL='C')

    def probe(path, flag):
        return subprocess.check_output([str(path), flag], env=probe_env, text=True).strip()

    def recognized(version):
        # cmd/go/internal/work/init.go accepts a gcc prefix, or this Clang
        # version pattern. GCC invoked as "cc" prints "cc (...)" instead.
        return version.startswith('gcc') or re.search(r'clang version [0-9]+\.[0-9]+', version)

    recorded = Path(command[0])
    version = probe(recorded, '--version')
    if recognized(version):
        return None
    if 'Free Software Foundation' not in version:
        raise RuntimeError('Go -asan cannot identify the recorded native C compiler; '
                           'refusing to substitute another compiler')
    target = probe(recorded, '-dumpmachine')
    full_version = probe(recorded, '-dumpfullversion')
    canonical = recorded.resolve(strict=True)
    candidates = [recorded.parent / 'gcc', canonical.parent / 'gcc']
    candidates.extend(sorted(recorded.parent.glob('gcc-*')))
    candidates.extend(sorted(canonical.parent.glob('gcc-*')))
    path_alias = shutil.which('gcc', path=env.get('PATH'))
    if path_alias:
        candidates.append(Path(path_alias))
    for alias in dict.fromkeys(candidates):
        if not alias.is_file() or not alias.samefile(recorded):
            continue
        if (recognized(probe(alias, '--version')) and probe(alias, '-dumpmachine') == target
                and probe(alias, '-dumpfullversion') == full_version):
            env['CC'] = shlex.join([str(alias)])
            return ('grocksdb: Go ASan compiler alias ' + str(recorded) + ' -> ' + str(alias)
                    + '; same executable=' + str(canonical) + '; target=' + target + '; version=' + full_version)
    raise RuntimeError('No Go ASan-compatible GCC alias names the recorded compiler with the same target/version')


def native_tsan_flags(go, env, cflags, ldflags):
    # Use effective GOFLAGS, including persistent `go env -w` settings.
    flags = subprocess.check_output([go, 'env', 'GOFLAGS'], env=env, text=True)
    race = False
    for flag in shlex.split(flags):
        name, separator, value = flag.partition('=')
        if name == '-race':
            race = not separator or value not in ('false', 'False', 'FALSE', '0', 'f', 'F')
    if race:
        raise RuntimeError('Native -fsanitize=thread cannot be combined with Go -race: '
                           'the two ThreadSanitizer runtimes have incompatible ABIs')
    # Match Go's own native TSan tests, not Go's separate race runtime:
    # https://go.dev/src/cmd/cgo/internal/testsanitizers/cc_test.go
    compiler = subprocess.check_output([*shlex.split(env['CC']), '--version'], env=env, text=True)
    if 'clang' not in compiler.lower():
        if 'gcc' not in compiler.lower() and 'Free Software Foundation' not in compiler:
            raise RuntimeError('Native TSan cgo qualification requires a GCC or Clang compiler')
        cflags.append('-fPIC')
        ldflags.extend(['-fPIC', '-static-libtsan'])
    # cmd/cgo recognizes this exact token, not -fsanitize=thread,undefined,
    # when generating its native TSan acquire/release annotations.
    cflags.append('-fsanitize=thread')
    options = env.get('TSAN_OPTIONS', '')
    # Go exits directly, so relying on native exit-time reporting can pass a
    # failing test. Keep all other runtime options and make reports fatal.
    # Reject an explicitly successful error exit instead of hiding findings.
    for option in options.split(':'):
        if option.startswith('exitcode=') and option.split('=', 1)[1] == '0':
            raise RuntimeError('TSAN_OPTIONS=exitcode=0 would hide native sanitizer failures')
    env['TSAN_OPTIONS'] = ':'.join(filter(None, (options, 'halt_on_error=1')))


def prepare_run(go, source, build, arguments, environ):
    libraries, instrumentation, runtime = extract_flags(arguments, build)
    env = dict(environ)
    env['CGO_ENABLED'] = '1'
    cflags = ['-I' + str(source / 'include/compat'), '-I' + str(source / 'include')]
    ldflags = [*libraries, '-lstdc++', '-pthread', '-ldl', '-lm']
    goflags, notices = [], []
    sanitizers = active_sanitizers(instrumentation)
    if instrumentation or runtime:
        env.update(native_compilers(build))
        cflags.extend(instrumentation)
        ldflags.extend([*instrumentation, *runtime])
        if 'address' in sanitizers:
            # Go performs the platform/compiler compatibility checks. An older
            # or unsupported toolchain must fail, never fall back to a partial
            # ASan run that omits Go's cgo memory/stack integration.
            alias_notice = asan_compiler_alias(env)
            if alias_notice:
                notices.append(alias_notice)
            goflags.append('-asan')
            notices.append('grocksdb: native sanitizer flags retained; Go ASan interoperation enabled')
        if 'thread' in sanitizers:
            if sanitizers.intersection(('address', 'memory', 'leak')):
                raise RuntimeError('Native TSan cannot be combined with address, memory, or leak sanitizers')
            native_tsan_flags(go, env, cflags, ldflags)
            goflags.append('-installsuffix=tsan')
            notices.append('grocksdb: native C/C++ and cgo TSan coverage only; Go code is not race-instrumented; '
                           'cgo synchronization annotations can hide races across the Go/C boundary '
                           '(https://go.dev/src/cmd/cgo/out.go)')
    env['CGO_CFLAGS'] = shlex.join(cflags)
    env['CGO_LDFLAGS'] = cgo_link_flags(ldflags)
    command = [go, 'test', *goflags, '-mod=readonly', '-count=1', '-parallel=1', '-v', './...']
    if instrumentation or runtime:
        notices.extend('grocksdb: ' + key + '=' + env[key]
                       for key in ('CC', 'CXX', 'CGO_CFLAGS', 'CGO_LDFLAGS'))
        if 'thread' in sanitizers:
            notices.append('grocksdb: TSAN_OPTIONS=' + env['TSAN_OPTIONS'])
        notices.append('grocksdb: command=' + shlex.join(command))
    return command, env, notices


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--go', required=True)
    parser.add_argument('--source', required=True, type=Path)
    parser.add_argument('--build', required=True, type=Path)
    args = parser.parse_args()
    command, env, notices = prepare_run(args.go, args.source, args.build,
                                       read_link_arguments(args.build), os.environ)
    for notice in notices:
        print(notice, file=sys.stderr, flush=True)
    with tempfile.TemporaryDirectory(prefix='axiom-grocksdb-subset-') as temporary:
        module = Path(temporary) / 'module'
        shutil.copytree(args.source / 'tests/compat/grocksdb', module)
        result = subprocess.run(command, cwd=module, env=env)
        return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
