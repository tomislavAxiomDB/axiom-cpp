#!/usr/bin/env python3
"""Freeze a matched-RSS Splinter WAL-off candidate without opening any database."""
import argparse
import json
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-main')
sys.path.insert(0, str(REPO / 'bench/checkpoints/20260921-bftree'))
from prepare_wal_off_axiom import digest, fields, replace_once, require
from prepare_wal_off_splinter import BINARY, LIBRARY

BASE = pathlib.Path('/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8')
AXIOM = pathlib.Path('/home/ubuntu/axiom-memtable8x-A-5b.20260922.iefgpbbm')


def main(predecessor, cache_mib, memtable_mib):
    require(predecessor.resolve() == predecessor and not predecessor.is_symlink(),
            'aliased predecessor path')
    require(type(cache_mib) is int and 6144 <= cache_mib <= 10240, 'cache outside tuning scope')
    require(type(memtable_mib) is int and 192 <= memtable_mib <= 1024, 'memtable outside tuning scope')
    prior = fields(predecessor / 'tracked-service.status')
    require(all(prior.get(k) == v for k, v in {'state': 'EXITED', 'exit': '0',
            'validation': 'PASS', 'permission_restore': 'PASS', 'result_dir': str(predecessor)}.items()),
            'raw predecessor is not validated/terminal')
    for directory in {predecessor, BASE}:
        subprocess.run(['sha256sum', '-c', 'completed-results.sha256'], cwd=directory,
                       check=True, stdout=subprocess.DEVNULL)
    require(digest(BASE / 'ycsb') == BINARY and digest(BASE / 'libsplinterdb.so') == LIBRARY,
            'qualified Splinter binary/library changed')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-splinter-matched-A-5b.20260922.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    pattern = 'axiom-ycsb-postload-splinter-matched-a-5b-20260922-*.service'
    unit = pattern.replace('*', tag)
    runner = (BASE / 'runner.sh').read_text()
    qualification = ('python3 -c \'import json; r=json.load(open("qualification/fresh-result.json")); '
                     'assert r["validation"] == "PASS" and r["wal_enabled"] is False')
    for old, new in (
        ('axiom-ycsb-postload-splinter-wal-off-a-5b-20260921-*.service', pattern),
        ('-ge 1073741824', '-ge 805306368'),
        ('-p splinterdb.cache_mb=6144', f'-p splinterdb.cache_mb={cache_mib}'),
        ('-p splinterdb.memtable_mb=192', f'-p splinterdb.memtable_mb={memtable_mib}'),
        ('cache_bytes=6442450944', f'cache_bytes={cache_mib * 2**20}'),
        ('run.log --telemetry --wal-disabled > summary.json',
         f'run.log --telemetry --wal-disabled --expected-cache-mib {cache_mib} '
         f'--expected-memtable-mib {memtable_mib} --expected-checkpoint-mib 4352 > summary.json'),
        (qualification + "'", qualification +
         f' and r["cache_capacity_bytes"] == {cache_mib * 2**20}' +
         f' and r["memtable_capacity_bytes"] == {memtable_mib * 2**20}' +
         ' and r["checkpoint_distance_bytes"] == 4563402752\''),
    ):
        runner = replace_once(runner, old, new)
    (root / 'runner.sh').write_text(runner)
    source = REPO / 'bench/checkpoints/20260920-splinter-96-bf'
    for path, name in (
        (BASE / 'ycsb', 'ycsb'), (BASE / 'libsplinterdb.so', 'libsplinterdb.so'),
        (BASE / 'workload.properties', 'workload.properties'),
        (source / 'validate.py', 'validate.py'),
        (REPO / 'bench/validate_ycsb_5b.py', 'validate_ycsb_5b.py'),
        (BASE / 'progress.py', 'progress.py'),
        (REPO / 'bench/sample_process_system_io.sh', 'sample_process_system_io.sh'),
        (REPO / 'bench/stop_tracked_ycsb_run.sh', 'stop_tracked_ycsb_run.sh'),
        (REPO / 'bench/checkpoints/20260921-bftree/qualify_splinter_wal_off.py', 'qualify.py'),
        (pathlib.Path(__file__), 'prepare-source.py'),
        (pathlib.Path(__file__).with_name('README.md'), 'decision-record.md'),
    ):
        shutil.copy2(path, root / name)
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
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    command = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
               '--property=Type=exec', '--property=KillMode=control-group',
               '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
               f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
               '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_REQUIRES_QUALIFICATION',
        root=str(root), unit=unit, argv=command, records=5000000000, operations=1000000000,
        wal_enabled=False, cache_bytes=cache_mib * 2**20, memtable_bytes=memtable_mib * 2**20,
        checkpoint_bytes=4352 * 2**20, predecessor=str(predecessor),
        baseline=str(BASE), matched_axiom=str(AXIOM), target_peak_rss_kib=12411220), indent=2) + '\n')
    inputs = [p for p in root.iterdir() if p.is_file()]
    (root / 'input.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(inputs)))
    print(json.dumps(dict(state='PREPARED_REQUIRES_QUALIFICATION', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('predecessor', type=pathlib.Path)
    parser.add_argument('--cache-mib', type=int, default=9472)
    parser.add_argument('--memtable-mib', type=int, default=512)
    args = parser.parse_args()
    main(args.predecessor, args.cache_mib, args.memtable_mib)
