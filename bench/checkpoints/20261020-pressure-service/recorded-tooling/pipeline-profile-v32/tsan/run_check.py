#!/usr/bin/env python3
"""One focused TSAN check: inline journal/test instrumented; release core is not."""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import time

ROOT = Path(__file__).resolve().parent
WORKTREE = Path('/home/ubuntu/axiom-pressure-service')
BUILD = Path('/mnt/ebs-archive/axiom-durability-build')
TARGET = BUILD / 'CMakeFiles/test_streaming_route_journal_overlap.dir'
SOURCE = WORKTREE / 'tests/test_streaming_route_journal_overlap.cpp'
BINARY = ROOT / 'test_streaming_route_journal_overlap_tsan'


def digest(path):
    value = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(block)
    return value.hexdigest()


def main():
    report = {
        'status': 'preparing focused check',
        'started_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
        'scope': 'New journal concurrency test and inline journal/header implementation instrumented with ThreadSanitizer. Existing release libaxiom_core.a and linked dependencies uninstrumented; this is not whole-engine race coverage.',
        'source_edits': False,
        'configuration_edits': False,
        'installs': False,
    }
    try:
        variables = {}
        for line in (TARGET / 'flags.make').read_text().splitlines():
            if ' = ' in line:
                key, value = line.split(' = ', 1)
                variables[key] = shlex.split(value)
        linked = shlex.split((TARGET / 'link.txt').read_text())
        libs = linked[linked.index('-o') + 2:]
        # Append -O1 after inherited release flags, leaving all ABI/configuration
        # definitions and dependency paths unchanged for this diagnostic binary.
        command = [linked[0], *variables['CXX_DEFINES'], *variables['CXX_INCLUDES'],
                   *variables['CXX_FLAGS'], '-O1', '-g', '-fno-omit-frame-pointer',
                   '-fsanitize=thread', str(SOURCE), '-Wl,--wrap=pwrite',
                   '-o', str(BINARY), *libs]
        report['commands'] = {'build': command, 'run': [str(BINARY)]}
        report['working_directory'] = str(BUILD)
        report['compiler_version'] = subprocess.check_output([linked[0], '--version'], text=True)
        inputs = [SOURCE, WORKTREE / 'include/streaming_route_journal.h',
                  WORKTREE / 'include/io_retry.h', WORKTREE / 'src/compaction.cpp',
                  BUILD / 'libaxiom_core.a', TARGET / 'flags.make', TARGET / 'link.txt']
        report['input_sha256'] = {str(path): digest(path) for path in inputs}
        (ROOT / 'commands.json').write_text(json.dumps(report['commands'], indent=2) + '\n')
        with (ROOT / 'build.log').open('w') as output:
            built = subprocess.run(command, cwd=BUILD, stdout=output,
                                   stderr=subprocess.STDOUT, timeout=180)
        report['build_exit_code'] = built.returncode
        if built.returncode != 0:
            report['status'] = 'build failed; no runtime claim'
            return
        report['binary_sha256'] = digest(BINARY)
        started = time.monotonic()
        ran = subprocess.run([str(BINARY)], cwd=BUILD, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=90)
        report['elapsed_seconds'] = time.monotonic() - started
        report['run_exit_code'] = ran.returncode
        (ROOT / 'run.log').write_text(ran.stdout)
        report['output'] = ran.stdout
        if 'WARNING: ThreadSanitizer: data race' in ran.stdout:
            report['status'] = 'race reported; inspect before benchmark'
        elif 'FATAL: ThreadSanitizer' in ran.stdout:
            report['status'] = 'ThreadSanitizer runtime unsupported for this invocation; no race result'
        elif ran.returncode == 0:
            report['status'] = 'focused instrumented journal test passed; uninstrumented core scope remains'
        else:
            report['status'] = 'test/runtime failed; inspect logs'
    except Exception as error:
        report['status'] = 'check failed'
        report['error'] = repr(error)
        raise
    finally:
        report['finished_utc'] = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
        (ROOT / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps({'status': report['status'], 'result': str(ROOT / 'result.json')}))


if __name__ == '__main__':
    main()
