#!/usr/bin/env python3
"""Prepare a 6GiB Splinter WAL-off A arm after an exact completed raw owner."""
import argparse
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

from prepare_wal_off_axiom import digest, fields, replace_once, require

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BASE = pathlib.Path('/home/ubuntu/axiom-splinter-96-tight-5b.20260920.1gqnJn4A/runs/A')
BINARY = '382e176cd5192a27bcaa2a44db7c095da3b234d3951d81051818be44b335095f'
LIBRARY = 'f78eafea0a8fa8925b62d577f750e2d2a20217f494d72f74673ee3272d7c0cfe'


def main(predecessor):
    require(predecessor.resolve() == predecessor and not predecessor.is_symlink(),
            'aliased predecessor path')
    prior = fields(predecessor / 'tracked-service.status')
    require(all(prior.get(k) == v for k, v in {'state': 'EXITED', 'exit': '0',
            'validation': 'PASS', 'permission_restore': 'PASS', 'result_dir': str(predecessor)}.items()),
            'raw predecessor is not validated/terminal')
    subprocess.run(['sha256sum', '-c', 'completed-results.sha256'], cwd=predecessor,
                   check=True, stdout=subprocess.DEVNULL)
    require(digest(BASE / 'ycsb') == BINARY and digest(BASE / 'libsplinterdb.so') == LIBRARY,
            'qualified Splinter binary/library changed')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-splinter-wal-off-A-5b.20260921.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    unit = f'axiom-ycsb-postload-splinter-wal-off-a-5b-20260921-{tag}.service'
    source = REPO / 'bench/checkpoints/20260920-splinter-96-bf'
    runner = (source / 'runner.sh').read_text()
    for old, new in (
        ('axiom-ycsb-postload-splinter-96-bf-*-5b-20260920-*.service',
         'axiom-ycsb-postload-splinter-wal-off-a-5b-20260921-*.service'),
        ('[[ $campaign_root == "${result%/runs/*}" && $workload == [BCDEF] ]]',
         '[[ $campaign_root == "$result" && $workload == A ]]'),
        ('python3 "$campaign_root/controller.py" --verify-predecessor "$workload"',
         '(cd "$predecessor" && sha256sum -c completed-results.sha256)\n'
         'sha256sum -c qualification/fresh-results.sha256\n'
         'python3 -c \'import json; r=json.load(open("qualification/fresh-result.json")); '
         'assert r["validation"] == "PASS" and r["wal_enabled"] is False\''),
        ('-p splinterdb.use_log=true', '-p splinterdb.use_log=false'),
        ('run.log --telemetry > summary.json', 'run.log --telemetry --wal-disabled > summary.json'),
    ):
        runner = replace_once(runner, old, new)
    (root / 'runner.sh').write_text(runner)
    for source_path, name in (
        (BASE / 'ycsb', 'ycsb'), (BASE / 'libsplinterdb.so', 'libsplinterdb.so'),
        (BASE / 'workload.properties', 'workload.properties'),
        (source / 'validate.py', 'validate.py'),
        (REPO / 'bench/validate_ycsb_5b.py', 'validate_ycsb_5b.py'),
        (BASE / 'progress.py', 'progress.py'),
        (REPO / 'bench/sample_process_system_io.sh', 'sample_process_system_io.sh'),
        (REPO / 'bench/stop_tracked_ycsb_run.sh', 'stop_tracked_ycsb_run.sh'),
        (pathlib.Path(__file__).with_name('qualify_splinter_wal_off.py'), 'qualify.py'),
    ):
        shutil.copy2(source_path, root / name)
    identity = dict(unit=unit, workload='A', campaign_root=str(root),
        expected_binary_sha256=BINARY, expected_library_sha256=LIBRARY,
        predecessor=str(predecessor), prior_unit=prior['unit'],
        prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
        prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
        prior_wrapper_pid=prior['wrapper_pid'], discard_bytes='1211180777472')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    bound = [predecessor / name for name in ('tracked-service.status', 'completed-results.sha256',
                                           'summary.json', 'run-identity.env')]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in bound))
    inputs = [p for p in root.iterdir() if p.is_file()]
    (root / 'input.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(inputs)))
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    command = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
               '--property=Type=exec', '--property=KillMode=control-group',
               '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
               f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
               '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_REQUIRES_QUALIFICATION',
        root=str(root), unit=unit, argv=command, records=5000000000, operations=1000000000,
        wal_enabled=False, cache_bytes=6442450944, predecessor=str(predecessor)), indent=2) + '\n')
    print(json.dumps(dict(state='PREPARED_REQUIRES_QUALIFICATION', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('predecessor', type=pathlib.Path)
    main(parser.parse_args().predecessor)
