#!/usr/bin/env python3
"""Freeze and optionally launch the already-qualified shared-cache 5B candidate."""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
PRIOR = pathlib.Path('/home/ubuntu/axiom-fpr-1x-quarter.20260923.c04qm3jo')
CONTROL = pathlib.Path('/home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg')
QUALIFIED = pathlib.Path('/home/ubuntu/axiom-shared-cache-smoke.20260923.v0EEjrLf')
SHA = 'b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4'


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def command(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def replace(text, old, new, count=1):
    require(text.count(old) == count, 'template changed: ' + old)
    return text.replace(old, new)


def runner_text():
    text = (PRIOR / 'runner.sh').read_text()
    for old, new in (
        ('axiom-ycsb-postload-fpr-1x-quarter-*.service', 'axiom-ycsb-postload-shared-cache-1x-*.service'),
        ('Flush workspace candidate refused:', 'Shared pipeline cache candidate refused:'),
        ('axiom.trlmap_governor_fpr=0.0125', 'axiom.trlmap_governor_fpr=0.025'),
        ('--axiom-target-fpr 0.0125', '--axiom-target-fpr 0.025 --axiom-cache-share-pipeline'),
        ('-p axiom.page_cache_bytes=65536', '-p axiom.page_cache_bytes=65536 -p axiom.page_cache_share_pipeline=true'),
        ('> flush-workspace.json; then', '> flush-workspace.json &&\n   python3 "$result/verify_full_cache.py" "$result" > shared-cache.json; then'),
        ('sha256sum run.log time.log', 'sha256sum shared-cache.json run.log time.log'),
    ):
        text = replace(text, old, new)
    return text


def validator_text():
    text = (PRIOR / 'validate.py').read_text()
    old_checks = '''        require(cache.get("budget_mb") == "0" and cache.get("slots") == "16", "cache capacity")
        require(cache.get("resident", "").isdigit() and 0 <= int(cache["resident"]) <= 16, "cache residents")'''
    new_checks = '''        if cache_share_pipeline:
            from verify_full_cache import check_foreground
            check_foreground(cache, memtable_pipeline_budget_bytes)
        else:
''' + '\n'.join('    ' + line for line in old_checks.splitlines())
    for old, new in (
        ('rolling_bottom=False, target_fpr="0.05"):', 'rolling_bottom=False, target_fpr="0.05", cache_share_pipeline=False):'),
        (old_checks, new_checks),
        ('"cache_capacity_bytes": 65536, "wal_enabled": wal_enabled,',
         '"cache_capacity_bytes": 65536 + (int(cache["elastic_bytes"]) if cache_share_pipeline else 0),\n'
         '            "cache_obligatory_floor_bytes": 65536, "cache_share_pipeline": cache_share_pipeline, "wal_enabled": wal_enabled,'),
        ('        args = parser.parse_args()', '        parser.add_argument("--axiom-cache-share-pipeline", action="store_true")\n        args = parser.parse_args()'),
        ('target_fpr=args.axiom_target_fpr)', 'target_fpr=args.axiom_target_fpr, cache_share_pipeline=args.axiom_cache_share_pipeline)'),
    ):
        text = replace(text, old, new)
    return text


def main(launch):
    old = dict(line.split('=', 1) for line in (PRIOR / 'tracked-service.status').read_text().splitlines() if '=' in line)
    expected = dict(state='EXITED', exit='0', validation='PASS', permission_restore='PASS',
                    unit='axiom-ycsb-postload-fpr-1x-quarter-c04qm3jo.service',
                    service_pid='1043221', service_start_ticks='55138801',
                    ycsb_pid='1043475', ycsb_start_ticks='55145786', finished_utc='2026-09-23T05:59:25Z')
    require(all(old.get(k) == v for k, v in expected.items()), 'exact terminal predecessor mismatch')
    require(command('systemctl', '--user', 'show', old['unit'], '-p', 'ActiveState', '--value') == 'inactive', 'predecessor active')
    require(command('systemctl', '--user', 'show', old['unit'], '-p', 'MainPID', '--value') == '0', 'predecessor PID')
    require(all(not pathlib.Path('/proc', old[k]).exists() for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'old process remains')
    for root, names in ((PRIOR, ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256')),
                        (CONTROL, ('input.sha256', 'completed-results.sha256')),
                        (QUALIFIED, ('input.sha256', 'results.sha256'))):
        for name in names:
            command('sha256sum', '--check', '--quiet', name, cwd=root)
    require(digest(QUALIFIED / 'ycsb') == SHA, 'unqualified binary')
    require('100% tests passed, 0 tests failed out of 24' in (QUALIFIED / 'qualified-gates.log').read_text(), 'qualification absent')
    # Immutable binaries/archives are hardlinked, not duplicated. Budget twice
    # the predecessor's measured output plus the runner's 768MiB safety floor.
    output_bytes = sum((PRIOR / n).stat().st_size for n in ('run.log', 'iostat.log', 'memory-samples.tsv', 'routing-samples.tsv', 'cpu-io-samples.tsv'))
    free = shutil.disk_usage('/home/ubuntu').free
    require(free >= 805306368 + 2 * output_bytes, 'insufficient measured root headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-shared-cache-1x.20260923.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-postload-shared-cache-1x-' + root.name.rsplit('.', 1)[1].replace('_', '-') + '.service'
    (root / 'runner.sh').write_text(runner_text())
    (root / 'validate.py').write_text(validator_text())
    for name in ('progress.py', 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh', 'verify_fold_policy.py', 'verify_workspace.py', 'build-config.txt'):
        shutil.copy2(PRIOR / name, root / name)
    for name in ('source-commit.txt', 'source.patch', 'source-additions.tar.gz', 'qualified-gates.log', 'qualified-asan-ubsan.log', 'qualified-tsan.log', 'shared_pipeline_cache.md'):
        shutil.copy2(QUALIFIED / name, root / name)
    os.link(QUALIFIED / 'ycsb', root / 'ycsb')
    os.link(PRIOR / 'source.tar.gz', root / 'source.tar.gz')
    require(digest(root / 'ycsb') == SHA, 'frozen binary mismatch')
    for name in ('prepare_full.py', 'verify_full_cache.py', 'full-decision-record.md'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'full-decision-record.md', root / 'decision-record.md')
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    for script in ('validate.py', 'verify_full_cache.py'):
        result = subprocess.run(['python3', '-B', str(root / script), '--self-test'], text=True, capture_output=True)
        (root / (script + '.tests.log')).write_text(result.stdout + result.stderr)
        require(result.returncode == 0, result.stderr)
    identity = dict(unit=unit, workload='A', expected_binary_sha256=SHA,
                    implementation_version='V39-shared-pipeline-cache', target_fpr='0.025',
                    source_commit=(root / 'source-commit.txt').read_text().strip(),
                    predecessor=str(PRIOR), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
                    prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
                    prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    previous = [PRIOR / name for name in ('tracked-service.status', 'input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256', 'RESULTS.md')]
    previous += [PRIOR / line.split(None, 1)[1] for line in (PRIOR / 'completed-results.sha256').read_text().splitlines()]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in sorted(set(previous))))
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
            '--property=LimitNOFILE=1048576',
            f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
            '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit,
        argv=argv, authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        binary_sha256=SHA, qualified_packet=str(QUALIFIED), baseline=str(CONTROL), predecessor=str(PRIOR),
        records=5000000000, operations=1000000000, load_clients=16, workload_clients=96,
        memtable_bytes=11960320, pipeline_bytes=637534208, obligatory_cache_bytes=65536,
        cache_share_pipeline=True, target_fpr='0.025', wal_enabled=False, no_stop_request=True,
        initial_root_free_bytes=free, predecessor_output_bytes=output_bytes), indent=2) + '\n')
    (root / 'input.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(root.iterdir()) if p.is_file()))
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    if launch:
        subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=launch), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launch', action='store_true')
    main(parser.parse_args().launch)
