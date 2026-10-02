#!/usr/bin/env python3
"""Candidate run: C2 paced + the L0 staging fix (no escape, no release, no caller
tracking), unchanged fresh-5B, two-hour growth workload on the raw first 2 TiB of
nvme2n1. Controls are the existing first C2, C2 repeat and original runs (same
offered stream); no control is rerun."""
import argparse
import hashlib

import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE/'growth_campaign.py').exists():
    sys.path.insert(0, str(HERE.parent/'20260926-frontier-and-realism'))
import growth_campaign as growth

REPO = pathlib.Path('/home/ubuntu/axiom-l0-staging-fix')
BUILD = pathlib.Path(json.loads((HERE/'build.json').read_text())['build'])
BASE_COMMIT = '6aa99bb'
ORIGINAL = pathlib.Path('/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k')
C2 = pathlib.Path('/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0')
C2_REPEAT = pathlib.Path('/home/ubuntu/axiom-c2-repeat.20260929.3t5nfqc0/growth.growth-3t5nfqc0/runs/axiom-on-growth-3t5nfqc0')
# Formal predecessor: the last COMPLETED (EXITED/0/PASS) run, as the 2026-09-28/29
# campaigns did after stopped runs. The device's actual last user, h7pi3mmj, exited
# with harness validation FAIL (fold-policy checker) and is verified clean below.
PREVIOUS = pathlib.Path('/home/ubuntu/axiom-c2-hybrid-run.20260929.i9_ak4lg/growth.growth-i9-ak4lg/runs/axiom-on-growth-i9-ak4lg')
LAST_USER = pathlib.Path('/home/ubuntu/axiom-release-run.20260930.h7pi3mmj/growth.growth-h7pi3mmj/runs/axiom-on-growth-h7pi3mmj')
ENV_ANCHOR = 'export AXIOM_ROLLING_OVERSIZED_FOLD=1\n'
ENVIRONMENT = 'export AXIOM_OPTIONAL_COMPACTION_MODE=paced\n'
OLD_CHECK = "    rg -q 'optional_pressure=foreground_scan_get_write optional_io=prequeue_workspace_share optional_runtime_cost=direct_foreground same_tier_scans=complete_substantial_cohort' run.log || fail missing-pressure-policy\n"
NEW_CHECK = OLD_CHECK.replace('prequeue_workspace_share', 'isolated_ranges_and_mixed_byte_rate')
CONFIG_CHECK = "    rg -q '^\\[config\\] optional_compaction_mode=paced$' run.log || fail wrong-compaction-mode\n"
# 2026-10-01 author: correct the fold-policy checker. The frozen F-on helper stays unchanged;
# the packet's own helper copy is replaced by the corrected checker before inputs are frozen.
FROZEN_FOLD_CHECKER_SHA256 = '0da7c9bd67d2c0ca6b7304a02b5d9f960550f43a91a599b704d874eb9aab6362'
CORRECTED_FOLD_CHECKER = HERE/'verify_fold_policy.py'


def bind_corrected_fold_checker(root):
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    frozen = growth.c.base.F_ROOT/'runs/F-on/verify_fold_policy.py'
    helper = root/'helpers'/'verify_fold_policy.py'
    assert digest(frozen) == digest(helper) == FROZEN_FOLD_CHECKER_SHA256
    assert not helper.samefile(frozen), 'packet helper must be a copy, not the frozen file'
    helper.unlink()
    shutil.copy2(CORRECTED_FOLD_CHECKER, helper)
    assert digest(frozen) == FROZEN_FOLD_CHECKER_SHA256
    assert digest(helper) == digest(CORRECTED_FOLD_CHECKER) != FROZEN_FOLD_CHECKER_SHA256


def paced_runner(text):
    assert text.count(ENV_ANCHOR) == 1 and text.count(OLD_CHECK) == 1
    return text.replace(ENV_ANCHOR, ENV_ANCHOR+ENVIRONMENT).replace(OLD_CHECK, NEW_CHECK+CONFIG_CHECK)


def last_user_clean(root):
    """The device's last user exited (it was not stopped) and released the device."""
    base = growth.c.base
    s = dict(l.split('=', 1) for l in (root/'tracked-service.status').read_text().splitlines() if '=' in l)
    assert s['state'] == 'FAILED' and s['exit'] == '1' and s['validation'] == 'FAIL', s
    assert s['permission_restore'] == 'PASS'
    assert base.command('systemctl', '--user', 'show', s['unit'], '-p', 'MainPID', '--value').strip() == '0'
    assert base.command('systemctl', '--user', 'show', s['unit'], '-p', 'ActiveState', '--value').strip() == 'inactive'
    for name in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        assert s[name].isdigit() and not pathlib.Path('/proc', s[name]).exists()
    # On a non-zero exit the runner's trap appends state=FAILED to tracked-service.status
    # AFTER completed-results.sha256 was written; verify every other hashed file.
    lines = [l for l in (root/'completed-results.sha256').read_text().splitlines()
             if not l.endswith('  tracked-service.status')]
    assert lines, 'empty result manifest'
    subprocess.run(['sha256sum', '--check', '--quiet', '-'], input='\n'.join(lines) + '\n',
                   text=True, cwd=root, check=True)
    return s


def tree_sources():
    names = subprocess.check_output(['git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard',
        'include', 'src', 'tests', 'lib', 'CMakeLists.txt'], cwd=REPO).split(b'\0')
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    return {p.decode(): digest(REPO/p.decode()) for p in sorted(set(names)) if p and (REPO/p.decode()).is_file()}


def continuation(root):
    c = growth.c
    assert not (root/'status.json').exists(), 'no automatic retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        c.base.completed(PREVIOUS)
        last_user_clean(LAST_USER)
        growth.build.common.prior.support.no_measurement()
        child = growth.child_path(root)
        growth.settings.configure(child)
        original = c.inputs.axiom_runner
        c.inputs.axiom_runner = lambda: paced_runner(original())
        result, identity = c.base.launch_arm(child, BUILD, 'axiom-on', PREVIOUS, support_root=root/'helpers')
        c.base.publish(root, 'RUNNING', active=identity, mode='paced', fix='l0-staging (no escape)', base_commit=BASE_COMMIT,
                       references=[str(C2), str(C2_REPEAT), str(ORIGINAL)])
        c.base.wait_inactive(result, identity['unit'])
        c.base.publish(root, 'REPORTING', result=str(result))
        report = c.report_offered.report(result, 'axiom-on-l0fix')
        assert all(p['generator_qualified'] for p in report['phases'])
        assert report['complete']['offered_stream_hash'] == 8670319918756205816
        c.base.freeze(result, 'offered-analysis.sha256', [result/'OFFERED-RESULTS.md', result/'offered-intervals.jsonl'])
        c.save(root/'comparison.json', dict(candidate=report,
            references={name: dict(root=str(path), summary=json.loads((path/'summary.json').read_text()))
                        for name, path in [('original', ORIGINAL), ('c2-first', C2), ('c2-repeat', C2_REPEAT)]},
            caveat='same offered stream; accepted histories and merge timing may differ; one candidate trial'))
        c.base.freeze(root, 'comparison-results.sha256', [root/'comparison.json'])
        c.base.publish(root, 'L0FIX_CANDIDATE_COMPLETE', comparison=str(root/'comparison.json'))
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    c = growth.c
    marker = HERE/'launch.json'
    assert not marker.exists(), 'already submitted; no automatic replacement'
    c.base.completed(PREVIOUS)
    last = last_user_clean(LAST_USER)
    growth.build.common.prior.support.no_measurement()
    assert json.loads((BUILD/'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=BUILD)
    qualified = json.loads((BUILD/'sources.json').read_text())
    assert tree_sources() == qualified, 'engine sources changed since qualification'
    assert shutil.disk_usage('/home/ubuntu').free >= 1200*2**20, 'durable evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-l0fix-run.20261001.', dir='/home/ubuntu'))
    growth.freeze_packet(root)
    bind_corrected_fold_checker(root)
    for name in ('run_fix.py', 'build.json', 'RESULT.md'):
        shutil.copy2(HERE/name, root/name)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-l0fix-'+tag+'.service'
    config = dict(root=str(root), unit=unit, build=str(BUILD), base_commit=BASE_COMMIT,
        mode='paced', release=False, previous=str(PREVIOUS), previous_kind='completed',
        device_last_user=str(LAST_USER), device_last_user_status={k: last[k] for k in
            ('state', 'exit', 'validation', 'permission_restore', 'finished_utc')},
        original=str(ORIGINAL), c2=str(C2), c2_repeat=str(C2_REPEAT),
        schedule=growth.settings.SCHEDULE, rates=growth.settings.RATES,
        fresh_records=5000000000, load_workers=16, service_workers=96,
        authorization='2026-10-01 author: "So then get rid of it and run things again!!" (release removed; '
                      'C2 + L0 staging fix only) on the real 5B protocol against existing controls',
        qualified_source_files=len(qualified), no_stop_request=True, no_control_rerun=True,
        fiocal_bracket=False, parent_evaluation_complete=False)
    c.save(root/'launch.json', config)
    c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=growth.child_path(root))
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root/'run_fix.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    group.add_argument('--check', action='store_true', help='verify predecessor and last device user only')
    args = parser.parse_args()
    if args.check:
        growth.c.base.completed(PREVIOUS); print(json.dumps(last_user_clean(LAST_USER), indent=2)); print('predecessor OK')
    else:
        launch() if args.launch else continuation(args.resume.resolve())
