#!/usr/bin/env python3
"""Lifetime payback pacing (v5) REPEAT: the v5 qualified binary (axiom-lifetime-qual
JPN3CyEm, uncommitted v5 on 2d89c63, first run njqxdgpg) run again unchanged to
measure run-to-run spread, after the v4 repeat vdpeyybi (order v4, v5, v4, v5).
Unchanged fresh-5B two-hour growth protocol on the raw first 2 TiB of nvme2n1.
Authorized 2026-10-03 by the author ("Let's do both repeats please")."""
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
SMOOTH2 = pathlib.Path('/home/ubuntu/axiom-smooth2-run.20261002.32nb_o6x/growth.growth-32nb-o6x/runs/axiom-on-growth-32nb-o6x')
NOADM = pathlib.Path('/home/ubuntu/axiom-noadm-run.20261002.d91kon_7/growth.growth-d91kon-7/runs/axiom-on-growth-d91kon-7')
PACE = pathlib.Path('/home/ubuntu/axiom-pace-run.20261002.744t252t/growth.growth-744t252t/runs/axiom-on-growth-744t252t')
FGPACE = pathlib.Path('/home/ubuntu/axiom-fgpace-run.20261002.fh20szte/growth.growth-fh20szte/runs/axiom-on-growth-fh20szte')
RELIEF = pathlib.Path('/home/ubuntu/axiom-relief-run.20261003.ul_6z5ic/growth.growth-ul-6z5ic/runs/axiom-on-growth-ul-6z5ic')
PAYBACK = pathlib.Path('/home/ubuntu/axiom-payback-run.20261003.clr6tdyu/growth.growth-clr6tdyu/runs/axiom-on-growth-clr6tdyu')
LIFETIME = pathlib.Path('/home/ubuntu/axiom-lifetime-run.20261003.njqxdgpg/growth.growth-njqxdgpg/runs/axiom-on-growth-njqxdgpg')
PAYBACK_REPEAT = pathlib.Path('/home/ubuntu/axiom-payback-repeat.20261003.vdpeyybi/growth.growth-vdpeyybi/runs/axiom-on-growth-vdpeyybi')
# Formal predecessor: vdpeyybi (v4 repeat), the last tracked run and the last
# device user.
PREVIOUS = PAYBACK_REPEAT
FPR5 = pathlib.Path('/home/ubuntu/axiom-fpr5-run.20261001.44fm254c/growth.growth-44fm254c/runs/axiom-on-growth-44fm254c')
FPR025 = pathlib.Path('/home/ubuntu/axiom-l0fix-run.20261001.pkljpskx/growth.growth-pkljpskx/runs/axiom-on-growth-pkljpskx')
OLD_FPR_ARG = '-p axiom.trlmap_governor_fpr=0.025'
NEW_FPR_ARG = '-p axiom.trlmap_governor_fpr=0.05'
OLD_FPR_REQUIRE = "require(cfg.get('trl_governor_fpr') == '0.025', 'Axiom target FPR')"
NEW_FPR_REQUIRE = "require(cfg.get('trl_governor_fpr') == '0.05', 'Axiom target FPR')"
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
    assert text.count(OLD_FPR_ARG) == 1 and 'trlmap_governor_fpr' not in text.replace(OLD_FPR_ARG, '')
    return (text.replace(ENV_ANCHOR, ENV_ANCHOR+ENVIRONMENT).replace(OLD_CHECK, NEW_CHECK+CONFIG_CHECK)
            .replace(OLD_FPR_ARG, NEW_FPR_ARG))


def bind_fpr_validator(root):
    """Make the packet's own validate_phases.py (a copy of the frozen tool, hardlinked
    root<->child) require the declared FPR 0.05, then re-freeze the child inputs."""
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    tool = growth.c.TOOLS/'validate_phases.py'
    packet, child = root/'validate_phases.py', growth.child_path(root)
    tool_sha = digest(tool)
    assert not packet.samefile(tool) and packet.samefile(child/'validate_phases.py')
    assert packet.stat().st_nlink == 2 and digest(packet) == tool_sha
    text = packet.read_text()
    assert text.count(OLD_FPR_REQUIRE) == 1 and text.count('trl_governor_fpr') == 1
    packet.write_text(text.replace(OLD_FPR_REQUIRE, NEW_FPR_REQUIRE))
    assert digest(tool) == tool_sha and packet.samefile(child/'validate_phases.py')
    manifest = child/'campaign-inputs.sha256'
    names = [line.split('  ', 1)[1] for line in manifest.read_text().splitlines()]
    manifest.unlink()
    growth.c.base.freeze(child, 'campaign-inputs.sha256', [pathlib.Path(n) for n in names])
    return dict(tool=str(tool), tool_sha256=tool_sha, packet_sha256=digest(packet))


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
        growth.build.common.prior.support.no_measurement()
        child = growth.child_path(root)
        growth.settings.configure(child)
        original = c.inputs.axiom_runner
        c.inputs.axiom_runner = lambda: paced_runner(original())
        result, identity = c.base.launch_arm(child, BUILD, 'axiom-on', PREVIOUS, support_root=root/'helpers')
        c.base.publish(root, 'RUNNING', active=identity, mode='paced', fix='l0-staging (no escape)', base_commit=BASE_COMMIT,
                       trl_governor_fpr='0.05', step='lifetime-payback-pacing-repeat',
                       references=[str(LIFETIME), str(PAYBACK_REPEAT), str(PAYBACK), str(RELIEF), str(FGPACE), str(PACE), str(NOADM), str(SMOOTH2), str(FPR5), str(FPR025), str(C2), str(C2_REPEAT), str(ORIGINAL)])
        c.base.wait_inactive(result, identity['unit'])
        c.base.publish(root, 'REPORTING', result=str(result))
        report = c.report_offered.report(result, 'axiom-on-lifetime-repeat')
        assert all(p['generator_qualified'] for p in report['phases'])
        assert report['complete']['offered_stream_hash'] == 8670319918756205816
        c.base.freeze(result, 'offered-analysis.sha256', [result/'OFFERED-RESULTS.md', result/'offered-intervals.jsonl'])
        c.save(root/'comparison.json', dict(candidate=report,
            references={name: dict(root=str(path), summary=json.loads((path/'summary.json').read_text()))
                        for name, path in [('lifetime-njqxdgpg', LIFETIME), ('payback-repeat-vdpeyybi', PAYBACK_REPEAT), ('payback-clr6tdyu', PAYBACK), ('relief-ul_6z5ic', RELIEF), ('fgpace-fh20szte', FGPACE), ('pace-744t252t', PACE), ('noadm-d91kon_7', NOADM), ('smooth2-32nb_o6x', SMOOTH2), ('fpr5-44fm254c', FPR5), ('fpr025-pkljpskx', FPR025),
                                           ('original', ORIGINAL), ('c2-first', C2),
                                                         ('c2-repeat', C2_REPEAT)]},
            caveat='same offered stream and same qualified binary as njqxdgpg; accepted histories and merge timing may differ; repeat trial'))
        c.base.freeze(root, 'comparison-results.sha256', [root/'comparison.json'])
        c.base.publish(root, 'LIFETIME_REPEAT_COMPLETE', comparison=str(root/'comparison.json'))
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    c = growth.c
    marker = HERE/'launch-lifetime-repeat.json'
    assert not marker.exists(), 'already submitted; no automatic replacement'
    previous = c.base.completed(PREVIOUS)
    growth.build.common.prior.support.no_measurement()
    assert json.loads((BUILD/'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=BUILD)
    qualified = json.loads((BUILD/'sources.json').read_text())
    assert tree_sources() == qualified, 'engine sources changed since qualification'
    assert shutil.disk_usage('/home/ubuntu').free >= 1200*2**20, 'durable evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-lifetime-repeat.20261004.', dir='/home/ubuntu'))
    growth.freeze_packet(root)
    bind_corrected_fold_checker(root)
    validator = bind_fpr_validator(root)
    for name in ('run_lifetime_repeat.py', 'build.json'):
        shutil.copy2(HERE/name, root/name)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-lifetimerep-'+tag+'.service'
    config = dict(root=str(root), unit=unit, build=str(BUILD), base_commit=BASE_COMMIT,
        mode='paced', release=False, trl_governor_fpr='0.05', fpr5_reference=str(FPR5),
        fpr025_reference=str(FPR025), step='lifetime payback pacing v5 repeat (binary of njqxdgpg)', repeat_of=str(LIFETIME), payback_repeat_reference=str(PAYBACK_REPEAT), payback_reference=str(PAYBACK), relief_reference=str(RELIEF), fgpace_reference=str(FGPACE), smooth2_reference=str(SMOOTH2), noadm_reference=str(NOADM), pace_reference=str(PACE),
        fpr_validator=validator, fold_checker='corrected (bench/checkpoints/20260930-l0-staging-fix)',
        previous=str(PREVIOUS), previous_kind='completed (last tracked run and last device user)',
        previous_status={k: previous[k] for k in
            ('state', 'exit', 'validation', 'permission_restore', 'finished_utc')},
        original=str(ORIGINAL), c2=str(C2), c2_repeat=str(C2_REPEAT),
        schedule=growth.settings.SCHEDULE, rates=growth.settings.RATES,
        fresh_records=5000000000, load_workers=16, service_workers=96,
        authorization='2026-10-02 author: "So why can\'t we push that big work at the same kind of timing? ... Pacing '
                      'when there\'s lots of foreground consumption (though still allowing some work to proceed) and then more '
                      'aggressive behavior when there is little going on in the foreground!" and "You need to actually run '
                      'representative evaluations!" (full 5B) against existing controls; v5 per 2026-10-03 author request: commit v4, then try the refinement; repeats per 2026-10-03 author: "Let\'s do both repeats please" (v4 repeat vdpeyybi, then this v5 repeat)',
        qualified_source_files=len(qualified), no_stop_request=True, no_control_rerun=False, approved_repeat=True,
        fiocal_bracket=False, parent_evaluation_complete=False)
    c.save(root/'launch.json', config)
    c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=growth.child_path(root))
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root/'run_lifetime_repeat.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


def dry_run(scratch):
    """Build the packet exactly as launch() does, in scratch, and check the bindings and
    the generated runner; no marker, no service, no device access."""
    c = growth.c
    c.base.completed(PREVIOUS)
    assert json.loads((BUILD/'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=BUILD)
    assert tree_sources() == json.loads((BUILD/'sources.json').read_text()), 'engine sources changed'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-lifetime-repeat-dry.', dir=scratch))
    growth.freeze_packet(root)
    bind_corrected_fold_checker(root)
    validator = bind_fpr_validator(root)
    child = growth.child_path(root)
    c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=child)
    text = (child/'validate_phases.py').read_text()
    assert NEW_FPR_REQUIRE in text and OLD_FPR_REQUIRE not in text
    growth.settings.configure(child)
    runner = paced_runner(c.inputs.axiom_runner())
    assert runner.count(NEW_FPR_ARG) == 1 and OLD_FPR_ARG not in runner
    assert runner.count(ENVIRONMENT) == 1 and runner.count(CONFIG_CHECK) == 1
    reference = (PACE/'runner.sh').read_text()
    return dict(root=str(root), validator=validator,
                runner_identical_to_744t252t=(runner.replace(str(child), '<child>') ==
                    reference.replace(str(PACE.parent.parent), '<child>')))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    group.add_argument('--check', action='store_true', help='verify predecessor and last device user only')
    group.add_argument('--dry-run', dest='dry', type=pathlib.Path, help='build and check the packet in this scratch dir')
    args = parser.parse_args()
    if args.dry:
        print(json.dumps(dry_run(args.dry.resolve()), indent=2))
    elif args.check:
        print(json.dumps(growth.c.base.completed(PREVIOUS), indent=2)); print('predecessor OK')
    else:
        launch() if args.launch else continuation(args.resume.resolve())
