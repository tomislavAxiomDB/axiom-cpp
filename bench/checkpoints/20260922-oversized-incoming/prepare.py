#!/usr/bin/env python3
"""Freeze one authorized 5B + 1B A candidate. Preparation never opens the DB."""
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-rolling-oversized')
HERE = REPO / 'bench/checkpoints/20260922-oversized-incoming'
BASE = pathlib.Path('/home/ubuntu/axiom-fresh-incoming-k-A-5b.20260922.ee8xjrgd')
PRIOR = pathlib.Path('/home/ubuntu/axiom-rolling-profile-load5b.20260922.ucv4han1')
BINARY = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE/ycsb')

def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)

def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()

def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)

def check_manifest(root, name):
    subprocess.run(['sha256sum', '-c', name], cwd=root, check=True, stdout=subprocess.DEVNULL)

def main():
    prior = fields(PRIOR / 'tracked-service.status')
    expected = dict(state='STOPPED_BY_USER', unit='axiom-ycsb-postload-profile-load5b-ucv4han1.service',
                    service_pid='735338', ycsb_pid='735528', permission_restore='PASS',
                    stop_request_utc='2026-09-22T19:51:26Z', implementation_abandoned='1')
    require(all(prior.get(k) == v for k, v in expected.items()), 'wrong stopped predecessor')
    for name in ('input.sha256', 'stopped-results.sha256'):
        check_manifest(PRIOR, name)
    control = fields(BASE / 'tracked-service.status')
    require(all(control.get(k) == v for k, v in dict(state='EXITED', exit='0',
            validation='PASS', permission_restore='PASS').items()), 'control not complete')
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        check_manifest(BASE, name)
    require(subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=REPO) ==
            (BASE / 'source-head.txt').read_bytes(), 'wrong branch base')
    require(subprocess.check_output(['git', 'branch', '--show-current'], cwd=REPO).strip() ==
            b'perf/rolling-oversized-incoming', 'wrong implementation branch')
    require('100% tests passed, 0 tests failed' in (HERE / 'gates.log').read_text(), 'gates incomplete')
    require('rolling_resident_fold' in (HERE / 'gates.log').read_text(), 'new fold gate absent')
    subprocess.run(['git', 'diff', '--check'], cwd=REPO, check=True)
    binary_sha = digest(BINARY)
    require(shutil.disk_usage('/home/ubuntu').free > (805306368 + BINARY.stat().st_size + (8<<20)),
            'root headroom before freeze')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-oversized-incoming-A-5b.20260922.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = f'axiom-ycsb-postload-oversized-incoming-axiom-a-5b-{tag}.service'
    runner = (BASE / 'runner.sh').read_text()
    replacements = (
        ('axiom-ycsb-postload-fresh-incoming-k-axiom-a-5b-*.service',
         'axiom-ycsb-postload-oversized-incoming-axiom-a-5b-*.service'),
        ('Fresh-output K Axiom candidate refused:', 'Oversized incoming Axiom candidate refused:'),
        ('    sudo -n chown root:disk "$raw"',
         '    if [[ $(field "$status" permission_restore) == PASS && $(stat -c "%U:%G %a" "$raw") == "root:disk 660" ]]; then return; fi\n    sudo -n chown root:disk "$raw"'),
        ('done < "$source_run/environment.txt"',
         'done < "$source_run/environment.txt"\nexport AXIOM_ROLLING_OVERSIZED_FOLD=1'),
        ('    *) fail unsupported-predecessor-terminal-kind ;;', '''    abandoned-implementation)
        [[ $(field "$prior_status" state) == STOPPED_BY_USER &&
           $(field "$prior_status" implementation_abandoned) == 1 &&
           $(field "$prior_status" stop_request_utc) == "$prior_stop_request_utc" &&
           $(field "$prior_status" started_utc) < "$prior_stop_request_utc" ]] || fail abandoned-predecessor-identity
        (cd "$predecessor" && sha256sum -c stopped-results.sha256) ;;
    *) fail unsupported-predecessor-terminal-kind ;;'''),
        (' > summary.json 2> validation.log; then',
         ' > summary.json 2> validation.log &&\n   rg -q "\\[config\\] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages" run.log &&\n   rg -q "\\[tiering\\] rolling-oversized-fold-commit" run.log; then'),
        ('sha256sum run.log time.log command.txt environment.txt preparation.env summary.json > completed-results.sha256',
         'sha256sum run.log time.log command.txt environment.txt preparation.env summary.json tracked-service.status cpu-io-samples.tsv iostat.log memory-samples.tsv routing-samples.tsv > completed-results.sha256'),
    )
    for old, new in replacements:
        require(runner.count(old) == 1, 'runner template changed: ' + old)
        runner = runner.replace(old, new)
    (root / 'runner.sh').write_text(runner)
    for name in ('validate.py', 'progress.py', 'sample_process_system_io.sh'):
        shutil.copy2(BASE / name, root / name)
    shutil.copy2('/home/ubuntu/axiom-main/bench/stop_tracked_ycsb_run.sh', root / 'stop_tracked_ycsb_run.sh')
    for name in ('prepare.py', 'README.md', 'gates.log', 'build.log', 'configure.log'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(BINARY, root / 'ycsb')
    require(digest(root / 'ycsb') == binary_sha, 'candidate copy mismatch')
    (root / 'source-head.txt').write_bytes(subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=REPO))
    (root / 'source.patch').write_bytes(subprocess.check_output(['git', 'diff', '--binary', 'HEAD'], cwd=REPO))
    subprocess.run(['tar', '-czf', str(root / 'source-additions.tar.gz'),
        'include/rolling_fold_policy.h', 'tests/test_trl_fresh_incoming.cpp',
        'tests/test_rolling_resident_fold.cpp', 'bench/checkpoints/20260922-oversized-incoming'],
        cwd=REPO, check=True)
    identity = dict(unit=unit, workload='A', expected_binary_sha256=binary_sha,
        predecessor=str(PRIOR), prior_unit=prior['unit'],
        prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
        prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
        predecessor_terminal_kind='abandoned-implementation', prior_stop_request_utc=prior['stop_request_utc'])
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    shutil.copy2(HERE / 'README.md', root / 'decision-record.md')
    bound = [PRIOR / name for name in ('tracked-service.status', 'stopped-results.sha256', 'stop-request.md')]
    bound += [BASE / name for name in ('source-head.txt', 'source.patch', 'source-additions.tar.gz',
                                     'tracked-service.status', 'completed-results.sha256')]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in bound))
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root),
        unit=unit, argv=argv, binary_sha256=binary_sha, source=str(REPO), control=str(BASE),
        predecessor=str(PRIOR), stop_request=None, records=5000000000, operations=1000000000,
        wal_enabled=False, cache_bytes=65536, rolling_bottom=True, rolling_oversized_fold=True,
        memtable_bytes=23920640, memtable_pipeline_budget_bytes=1275068416), indent=2)+'\n')
    inputs = sorted(p for p in root.iterdir() if p.is_file())
    (root / 'input.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in inputs))
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    require(shutil.disk_usage(root).free >= 805306368, 'root headroom after freeze')
    print(json.dumps(dict(root=str(root), unit=unit, binary_sha256=binary_sha)))

if __name__ == '__main__':
    main()
