#!/usr/bin/env python3
"""Freeze the idle-release implementation and RUN the native qualification."""
import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
OLD = pathlib.Path('/home/ubuntu/axiom-shared-cache-smoke.20260923.v0EEjrLf')
BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    gates = (HERE / 'idle-final-gates.log').read_text()
    assert '100% tests passed, 0 tests failed out of 38' in gates, gates[-2000:]
    for log in ('idle-asan-ubsan.log', 'idle-tsan.log'):
        text = (HERE / log).read_text()
        assert 'pressure policy and lifetimes passed' in text and 'WARNING:' not in text
    subprocess.run(['git', 'diff', '--check'], cwd=REPO, check=True)
    assert shutil.disk_usage('/home/ubuntu').free > (768 + 4 * 110 + 60) * 2**20
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-shared-cache-smoke.idle.20260923.', dir='/home/ubuntu'))
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-shared-cache-smoke-db.idle.', dir='/mnt/nvme1'))
    unit = 'axiom-ycsb-native-calibration-shared-cache-idle-' + root.name.rsplit('.', 1)[1].replace('_', '-') + '.service'
    shutil.copy2(BUILD / 'ycsb', root / 'ycsb')
    for name in ('environment.txt', 'workload.properties'):
        shutil.copy2(OLD / name, root / name)
    shutil.copy2(BUILD / 'CMakeCache.txt', root / 'build-config.txt')
    for name in ('smoke.sh', 'verify_smoke.py', 'prepare_idle_smoke.py', 'idle-release-decision.md'):
        shutil.copy2(HERE / name, root / name)
    for old, new in (('idle-final-gates.log', 'qualified-gates.log'),
                     ('idle-asan-ubsan.log', 'qualified-asan-ubsan.log'),
                     ('idle-tsan.log', 'qualified-tsan.log')):
        shutil.copy2(HERE / old, root / new)
    shutil.copy2(REPO / 'docs/shared_pipeline_cache.md', root / 'shared_pipeline_cache.md')
    (root / 'source-commit.txt').write_text(subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=REPO, text=True))
    with (root / 'source.patch').open('wb') as out:
        subprocess.run(['git', 'diff', '--binary', 'HEAD'], cwd=REPO, stdout=out, check=True)
    with (root / 'source.tar.gz').open('wb') as out:
        subprocess.run(['git', 'archive', '--format=tar.gz', 'HEAD'], cwd=REPO, stdout=out, check=True)
    extra = subprocess.check_output(['git', 'ls-files', '--others', '--exclude-standard', '-z',
                                    'include', 'src', 'tests', 'docs'], cwd=REPO)
    with (root / 'source-additions.tar.gz').open('wb') as out:
        subprocess.run(['tar', '-czf', '-', '--null', '-T', '-'], input=extra, cwd=REPO, stdout=out, check=True)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
            '/usr/bin/bash', str(root / 'smoke.sh'), str(root), str(scratch), unit]
    (root / 'launch.json').write_text(json.dumps(dict(root=str(root), unit=unit, scratch=str(scratch),
        argv=argv, binary_sha256=digest(root / 'ycsb'), candidate='idle-write-pipeline-release'), indent=2) + '\n')
    (root / 'input.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(root.iterdir()) if p.is_file()))
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=True), indent=2))


if __name__ == '__main__':
    main()
