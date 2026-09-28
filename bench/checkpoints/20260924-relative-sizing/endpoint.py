#!/usr/bin/env python3
"""Same-binary E qualification -> fresh5B/E200M -> report. No control/retry/stop."""
import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

# A frozen copy can execute from a result root; production engine inputs are
# always linked from the exact validated predecessor, never from a build tree.
HERE = pathlib.Path('/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260924-relative-sizing')
sys.path.insert(0, str(HERE))
import prepare
import followup
from shared_followup import publish

INITIAL = pathlib.Path('/home/ubuntu/axiom-relative-sizing-5b-on.20260924.fk6gz73v')
SHA = 'a2c3795ba597c2baf7850691b5adeb30ee43c3ee6d6975d61ad918b9381977c8'
REVISION = 'all-tier-growth-v5'
campaign, support = prepare.campaign, prepare.support
require, command, digest = prepare.require, prepare.command, prepare.digest


def arm(qualification):
    require(type(qualification) is bool, 'explicit qualification flag')
    return dict(workload='E', records=10_000_000 if qualification else 5_000_000_000,
                operations=20_000_000 if qualification else 200_000_000, sharing=True)


def runner_text(text):
    text = campaign.replace_one(text,
        '[[ $workload == M1 || $workload == E || $workload == F ]]',
        '[[ $workload == E ]]')
    return campaign.replace_one(text, '[[ $workload == M1 ]] || fail qualification-profile',
                                '[[ $workload == E ]] || fail qualification-profile')


def identity(root, config, qualification):
    expected = dict(root=str(root), candidate='all-tier-scan-endpoint', revision=REVISION,
                    binary_sha256=SHA, qualification_only=qualification, **arm(qualification))
    require(all(config.get(k) == v for k, v in expected.items()) and
            config.get('sharing') is True and config.get('qualification_only') is qualification,
            'wrong endpoint identity')
    phase = 'qualify' if qualification else '5b'
    require(config.get('unit', '').startswith('axiom-ycsb-eval-static-endpoint-'+phase+'-') and
            config['unit'].endswith('.service'), 'wrong endpoint unit')
    if qualification:
        require(config.get('predecessor') == str(INITIAL), 'wrong endpoint initial predecessor')


def completed(root, qualification):
    config = json.loads((root/'candidate.json').read_text())
    identity(root, config, qualification)
    campaign.SHA = SHA
    status, _ = campaign.verify_completed(root, config['unit'], arm(qualification))
    require(prepare.MARKER in (root/'run.log').read_text(), 'all-tier policy not activated')
    return status


def initial_completed():
    config = json.loads((INITIAL/'candidate.json').read_text())
    require(config.get('revision') == REVISION and config.get('binary_sha256') == SHA and
            config.get('sharing') is True, 'wrong qualified engine predecessor')
    old = prepare.full_predecessor(INITIAL, config)
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=INITIAL)
    require(support.live('axiom-ycsb-eval-static-sizing-all-tier-followup-dgchmfa2.service') ==
            dict(MainPID='0', ActiveState='inactive'), 'previous continuation active')
    return old


def launch(prior=None):
    qualification = prior is None
    require(shutil.disk_usage('/home/ubuntu').free >= (768+300)*2**20,
            'root evidence headroom')
    previous = INITIAL if qualification else prior.resolve()
    old = initial_completed() if qualification else completed(previous, True)
    if not qualification:
        require(not (previous/'next-run.json').exists(), 'endpoint full successor already launched')
    phase = 'qualify' if qualification else '5b'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-all-tier-e-'+phase+'.20260924.',
                                        dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-endpoint-'+phase+'-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    for name in prepare.FILES:
        if name != 'runner.sh':
            os.link(previous/name, root/name)
    if qualification:
        (root/'runner.sh').write_text(runner_text((previous/'runner.sh').read_text()))
    else:
        os.link(previous/'runner.sh', root/'runner.sh')
    require(digest(root/'ycsb') == SHA, 'binary changed')
    settings = arm(qualification)
    env = dict(unit=unit, workload='E', records=str(settings['records']), sharing='true',
        expected_binary_sha256=SHA, implementation_version='V39-all-tier-growth-E',
        predecessor=str(previous), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (root/'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    paths = [previous/name for name in ('tracked-service.status', 'input.sha256',
                                       'manifest.sha256', 'completed-results.sha256')]
    paths += [previous/line.split(None, 1)[1] for line in
              (previous/'completed-results.sha256').read_text().splitlines()]
    support.freeze(root, 'predecessor.sha256', paths)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root/'runner.sh'), '--inside']
    config = dict(root=str(root), candidate='all-tier-scan-endpoint', revision=REVISION,
        unit=unit, binary_sha256=SHA, predecessor=str(previous), qualification_only=qualification,
        argv=argv, no_new_control=True, no_stop_request=True, no_engine_change=True, **settings)
    identity(root, config, qualification)
    (root/'candidate.json').write_text(json.dumps(config, indent=2)+'\n')
    for name in ('endpoint.py', 'test_endpoint.py', 'report_endpoint.py'):
        shutil.copy2(HERE/name, root/name)
    shutil.copy2(HERE/'DECISION.md', root/'endpoint-decision.md')
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    command('bash', '-n', str(root/'runner.sh'))
    subprocess.run(argv, check=True)
    value = dict(root=str(root), unit=unit, binary_sha256=SHA, **settings)
    print(json.dumps(value, indent=2), flush=True)
    return value


def continuation(root, qualified):
    require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    config = json.loads((qualified/'candidate.json').read_text())
    identity(qualified, config, True)
    try:
        publish(root, 'NATIVE_QUALIFICATION', qualification=str(qualified), unit=config['unit'])
        followup.wait_inactive(config['unit'], qualified/'tracked-service.status')
        successor = launch(qualified)
        with (qualified/'next-run.json').open('x') as out:
            json.dump(successor, out, indent=2)
        full = pathlib.Path(successor['root'])
        publish(root, 'FULL_RUNNING', successor=successor)
        followup.wait_inactive(successor['unit'], full/'tracked-service.status')
        completed(full, False)
        publish(root, 'REPORTING', successor=successor)
        subprocess.run([sys.executable, '-B', str(full/'report_endpoint.py'), str(full)], check=True)
        publish(root, 'COMPLETE', successor=successor)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start():
    qualified = launch()
    qroot = pathlib.Path(qualified['root'])
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-all-tier-e-followup.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-endpoint-followup-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(qroot/'endpoint.py'), '--continue', str(root), str(qroot)]
    (root/'launch.json').write_text(json.dumps(dict(root=str(root), unit=unit,
        qualification=qualified, argv=argv, no_stop_request=True), indent=2)+'\n')
    subprocess.run(argv, check=True)
    print(json.dumps(dict(continuation=str(root), unit=unit, qualification=qualified), indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--continue', dest='continuation', nargs=2, type=pathlib.Path)
    args = parser.parse_args()
    start() if args.launch else continuation(*(p.resolve() for p in args.continuation))
