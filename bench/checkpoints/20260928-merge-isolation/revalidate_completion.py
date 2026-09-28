#!/usr/bin/env python3
"""Resolve the exact completed candidate's obsolete wrapper-label check.

Never change original logs, status, runner or validation outputs. Re-run every
validator into a separate, immutable receipt; no benchmark is launched/stopped.
"""
import hashlib
import json
import pathlib
import re
import stat
import subprocess
import sys

CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0')
ROOT = CAMPAIGN/'growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0'
IDENTITY = dict(service_pid='1392047', service_start_ticks='98486598',
    ycsb_pid='1392268', ycsb_start_ticks='98493576', wrapper_pid='1392265')
UNIT = 'axiom-ycsb-eval-static-phases-growth-g5uh29i0-axiom-on.service'
COORDINATOR = 'axiom-ycsb-merge-isolated-g5uh29i0.service'
LABEL = ('optional_pressure=foreground_scan_get_write '
    'optional_io=isolated_ranges_and_mixed_byte_rate '
    'optional_runtime_cost=direct_foreground same_tier_scans=complete_substantial_cohort')


def digest(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def main():
    fields = dict(line.split('=', 1) for line in
        (ROOT/'tracked-service.status').read_text().splitlines() if '=' in line)
    assert all(fields[k] == v for k, v in IDENTITY.items())
    assert fields['unit'] == UNIT and fields['result_dir'] == str(ROOT)
    assert fields['state'] == 'FAILED' and fields['exit'] == '1'
    assert fields['permission_restore'] == 'PASS'
    for pid in ('1392023', IDENTITY['service_pid'], IDENTITY['ycsb_pid'], IDENTITY['wrapper_pid']):
        assert not pathlib.Path('/proc', pid).exists(), pid
    for unit in (UNIT, COORDINATOR):
        for prop, expected in (('ActiveState', 'inactive'), ('MainPID', '0')):
            assert subprocess.check_output(['systemctl', '--user', 'show', unit,
                '-p', prop, '--value'], text=True).strip() == expected
    assert json.loads((CAMPAIGN/'status.json').read_text())['state'] == 'HALTED'
    assert re.search(r'^\s*Exit status: 0$', (ROOT/'time.log').read_text(), re.M)
    assert (ROOT/'service.log').read_text().splitlines()[-1] == (
        'Shared pipeline cache candidate refused: missing-pressure-policy')
    log = (ROOT/'run.log').read_text()
    assert log.count(LABEL) == 1
    assert 'optional_io=prequeue_workspace_share' not in log
    assert 'scheduling=required-first-least-active optional-range-limit=7' in log
    assert '[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages' in log
    assert re.search(r'rolling_relative_sizing=1 reference=largest_next_tier_run .*'
        r'optional_growth_bound=fanout_or_full_feeder growth_scope=all_disk_tiers', log)
    device = pathlib.Path('/dev/nvme2n1').stat()
    assert device.st_uid == 0 and stat.S_IMODE(device.st_mode) == 0o660
    for manifest in ('input.sha256', 'manifest.sha256', 'qualification.sha256'):
        subprocess.run(['sha256sum', '--check', '--quiet', manifest], cwd=ROOT, check=True)
    dest = CAMPAIGN/'reviewed-completion'
    dest.mkdir()  # No overwrite/retry hiding an earlier verdict.
    commands = {
        'summary': [ROOT.parent.parent/'validate_offered.py', ROOT, '--engine', 'axiom',
            '--value-model', 'long-tail-mean120', '--workload-model', 'mixgraph-growth-variable',
            '--records', '5000000000', '--clients', '96', '--schedule',
            ','.join(['M1:1200000']*6), '--rates', '100000,200000,350000,500000,350000,200000', '--sharing'],
        'fold-policy': [ROOT/'verify_fold_policy.py', ROOT/'run.log'],
        'flush-workspace': [ROOT/'verify_workspace.py', ROOT/'run.log'],
        'shared-cache': [ROOT/'verify_cache_mode.py', ROOT, 'true'],
    }
    for name, args in commands.items():
        with (dest/(name+'.json')).open('x') as out, (dest/(name+'.stderr')).open('x') as err:
            subprocess.run([sys.executable, '-B', *map(str, args)], stdout=out, stderr=err, check=True)
        assert json.loads((dest/(name+'.json')).read_text()) == json.loads((ROOT/(name+'.json')).read_text())
    summary = json.loads((dest/'summary.json').read_text())
    assert summary['validation'] == 'PASS' and summary['complete']['valid']
    assert summary['complete']['offered_stream_hash'] == 8670319918756205816
    assert len(summary['phases']) == 6 and all(p['generator_qualified'] for p in summary['phases'])
    paths = sorted(p for p in ROOT.iterdir() if p.is_file())
    receipt = dict(state='VALIDATED_ENGINE_COMPLETE', root=str(ROOT), identity=IDENTITY,
        native_exit=0, workload_validation='PASS', generator_gates=6,
        wrapper_state_preserved='FAILED/1: obsolete policy-log label only',
        scheduled_workload_seconds=7200, cleanup_seconds=summary['complete']['cleanup_seconds'],
        input_sha256={str(p): digest(p) for p in paths},
        reviewed_outputs_sha256={p.name: digest(p) for p in dest.iterdir() if p.is_file()},
        benchmark_restarted=False, original_artifacts_modified=False)
    with (dest/'receipt.json').open('x') as out:
        json.dump(receipt, out, indent=2); out.write('\n')
    print(json.dumps(dict(state=receipt['state'], receipt=str(dest/'receipt.json'))))


if __name__ == '__main__':
    main()
