#!/usr/bin/env python3
"""Axiom CI suite runner: one tier of the whole unit suite, for any CI service.

Encodes the rules of docs/devops_checklist.md section 0:
  * Tests matching NEVER_RUN are compiled but never executed (database_nowal_rotation, and zstd's own
    slow fuzzers). This list is fixed here, not configurable.
  * The gate fails on ANY failing test. A failure is rerun alone only to report whether it also fails
    without parallel load; passing alone does not pass the gate.
  * On a shared benchmark machine the run holds the serial benchmark lock (--lock) for its whole
    duration and fails at once if another job holds it.
  * Never pushes and never inspects remotes.

Tiers (docs/production/ACTIVE.md, 2026-11-03, 32-core host, 8 tests at a time):
  pre-merge   --mode release    build ~2 min, 289 tests ~175 s
  post-merge  --mode sanitizer  Debug + ASan/UBSan, build ~2 min, 289 tests ~640 s (rolling_sizing alone at the end)
              --mode tsan       Debug -O1 + ThreadSanitizer with tests/tsan.supp; any race report fails the test
              --mode portable   release built for x86-64-v2 instead of the build machine (-march=native)

Tests leak scratch directories named /tmp/axiom-* (/tmp here is a quota-limited tmpfs). After a passing
run the ones this run created are removed; a failing run keeps them as evidence and lists them.

Every tier builds with -DAXIOM_BUILD_RELATIONAL_COMPARISON=ON, as every whole-suite gate run has, so the
machine needs libpq. Machine-specific configure arguments (libpq paths, FetchContent source mirrors) come
from --cmake-args-file, one argument per line, '#' starting a comment line.

usage: run_suite.py --out DIR [--mode release|sanitizer] [--source DIR] [--jobs N] [--lock PATH]
                    [--cmake-args-file PATH] [--cmake-arg ARG ...]
Writes DIR/status.json, DIR/junit.xml and one log per step. Exit status 0 only when every test passed.
"""
import argparse, datetime, fcntl, glob, json, os, re, shutil, subprocess, sys, time
from pathlib import Path

NEVER_RUN = '^(database_nowal_rotation|fuzzer|zstreamtest)$'
SANITIZER_FLAGS = '-fsanitize=address,undefined -fno-sanitize-recover=all'
TSAN_FLAGS = '-fsanitize=thread -O1'
PORTABLE_MARCH = 'x86-64-v2'


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--mode', choices=('release', 'sanitizer', 'tsan', 'portable'), default='release')
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument('--jobs', type=int, default=8, help='tests run concurrently')
    parser.add_argument('--build-jobs', type=int, default=os.cpu_count() or 8)
    parser.add_argument('--lock', type=Path, help='serial benchmark lock to hold (flock -n semantics)')
    parser.add_argument('--cmake-args-file', type=Path,
                        help="this machine's extra configure arguments, one per line; '#' starts a comment line")
    parser.add_argument('--cmake-arg', action='append', default=[], help='extra configure argument (repeatable)')
    args = parser.parse_args()

    out = args.out
    out.mkdir(parents=True, exist_ok=False)
    sanitizer = args.mode == 'sanitizer'
    tsan = args.mode == 'tsan'
    timeout = '3600' if sanitizer or tsan else '1800'
    state = {'state': 'RUNNING', 'mode': args.mode, 'never_run': NEVER_RUN, 'steps': [], 'source': str(args.source)}

    def utc():
        return datetime.datetime.now(datetime.timezone.utc).isoformat()

    def save():
        (out / 'status.json').write_text(json.dumps(state, indent=2) + '\n')

    def run(name, argv, check=True):
        step = {'name': name, 'argv': list(map(str, argv)), 'start': utc()}
        state['steps'].append(step); save()
        with (out / (name + '.log')).open('w') as log:
            step['returncode'] = subprocess.call(step['argv'], stdout=log, stderr=subprocess.STDOUT)
        step['end'] = utc(); save()
        if check and step['returncode']:
            raise RuntimeError(f'{name} failed, see {out / (name + ".log")}')
        return step['returncode']

    lock = None
    try:
        if args.lock:
            lock = open(args.lock, 'a')
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)  # fails at once if held
        started = time.time() - 1
        state['commit'] = subprocess.check_output(['git', '-C', str(args.source), 'rev-parse', 'HEAD'], text=True).strip()
        state['dirty'] = subprocess.check_output(['git', '-C', str(args.source), 'status', '--short'],
                                                 text=True).splitlines()
        save()
        build = out / 'build'
        configure = ['cmake', '-S', str(args.source), '-B', str(build), '-DBUILD_TESTING=ON',
                     '-DAXIOM_BUILD_RELATIONAL_COMPARISON=ON', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON']
        if sanitizer:
            configure += ['-DCMAKE_BUILD_TYPE=Debug', f'-DCMAKE_CXX_FLAGS=-DAXIOM_INSTRUMENT=0 {SANITIZER_FLAGS}',
                          '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined']
        elif tsan:
            configure += ['-DCMAKE_BUILD_TYPE=Debug', f'-DCMAKE_CXX_FLAGS=-DAXIOM_INSTRUMENT=0 {TSAN_FLAGS}',
                          '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread']
        else:
            configure += ['-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_CXX_FLAGS=-DAXIOM_INSTRUMENT=0']
            if args.mode == 'portable':
                configure += [f'-DAXIOM_MARCH={PORTABLE_MARCH}']
        if args.cmake_args_file:
            state['cmake_args_file'] = str(args.cmake_args_file)
            configure += [line.strip() for line in args.cmake_args_file.read_text().splitlines()
                          if line.strip() and not line.strip().startswith('#')]
        configure += args.cmake_arg
        run('configure', configure)
        run('compile', ['cmake', '--build', str(build), f'-j{args.build_jobs}'])
        listing = subprocess.check_output(['ctest', '-N', '--test-dir', str(build), '-E', NEVER_RUN], text=True)
        state['tests_selected'] = int(re.search(r'Total Tests: (\d+)', listing).group(1)); save()
        env = dict(os.environ, MALLOC_ARENA_MAX=os.environ.get('MALLOC_ARENA_MAX', '16'))
        if tsan:
            # Default exitcode 66 when any race was reported; keep running to collect every report.
            # die_after_fork=0: the engine never forks; crash tests fork a child that opens the database,
            # and TSan otherwise kills that child when it starts the engine's threads.
            env['TSAN_OPTIONS'] = (f"suppressions={args.source / 'tests' / 'tsan.supp'} halt_on_error=0 "
                                   "second_deadlock_stack=1 die_after_fork=0")
            state['tsan_options'] = env['TSAN_OPTIONS']
        step = {'name': 'ctest', 'start': utc()}; state['steps'].append(step); save()
        with (out / 'ctest.log').open('w') as log:
            rc = subprocess.call(['ctest', '--test-dir', str(build), '-E', NEVER_RUN, f'-j{args.jobs}',
                                  '--timeout', timeout, '--output-on-failure', '--output-junit', str(out / 'junit.xml')],
                                 stdout=log, stderr=subprocess.STDOUT, env=env)
        step['returncode'] = rc; step['end'] = utc()
        failed_file = build / 'Testing' / 'Temporary' / 'LastTestsFailed.log'
        failed = [l.split(':', 1)[1].strip() for l in failed_file.read_text().splitlines()] \
            if rc and failed_file.exists() else []
        if rc and not failed:
            failed = ['<ctest exited nonzero without a failed-test list>']
        state['failed'] = failed; state['alone'] = {}; save()
        for name in failed:
            if name.startswith('<') or re.fullmatch(NEVER_RUN.strip('^$'), name):
                continue
            with (out / f'alone-{re.sub(r"[^A-Za-z0-9_.-]", "_", name)}.log').open('w') as log:
                state['alone'][name] = subprocess.call(
                    ['ctest', '--test-dir', str(build), '-R', '^' + re.escape(name) + '$', '--timeout', timeout,
                     '--output-on-failure'], stdout=log, stderr=subprocess.STDOUT, env=env)
            save()
        leftovers = [d for d in glob.glob('/tmp/axiom-*')
                     if os.path.exists(d) and os.stat(d).st_uid == os.getuid() and os.stat(d).st_mtime >= started]
        if failed:
            state['scratch_kept'] = leftovers
        else:
            for d in leftovers:
                shutil.rmtree(d, ignore_errors=True)
            state['scratch_removed'] = len(leftovers)
        state['state'] = 'PASS' if not failed else 'FAIL'
    except BaseException as error:
        state['state'] = 'ERROR'; state['error'] = repr(error)
        save()
        raise
    finally:
        state['finished'] = utc(); save()
        if lock:
            lock.close()
    print(json.dumps({k: state.get(k) for k in ('state', 'mode', 'commit', 'tests_selected', 'failed', 'alone')}))
    return 0 if state['state'] == 'PASS' else 1


if __name__ == '__main__':
    sys.exit(main())
