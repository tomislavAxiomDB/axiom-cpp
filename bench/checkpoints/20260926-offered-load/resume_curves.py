#!/usr/bin/env python3
"""Explicitly resume only unlaunched arms after the initial AxiomC arm completes.

Preserve the failed coordinator/evidence; no engine run is retried or stopped.
This is for the inspected evidence-headroom guard after the first completed arm.
"""
import argparse
import importlib.util
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

ORIGINAL = pathlib.Path('/home/ubuntu/axiom-offered-curves.20260926.hh85prv6')


def modules():
    sys.path.insert(0, str(ORIGINAL))
    import offered_campaign
    return offered_campaign


def verify(c):
    status = json.loads((ORIGINAL / 'status.json').read_text())
    assert status['state'] == 'HALTED' and status['error'] in ('next-arm evidence headroom', 'Rocks scratch space'), status
    old = json.loads((ORIGINAL / 'launch.json').read_text())
    assert c.base.command('systemctl', '--user', 'show', old['unit'], '-p', 'MainPID', '--value').strip() == '0'
    first = c.profile_root(ORIGINAL, 'C') / 'runs/axiom-on-c-hh85prv6'
    c.base.completed(first)
    c.base.command('sha256sum', '--check', '--quiet', 'offered-analysis.sha256', cwd=first)
    assert len(list(ORIGINAL.rglob('candidate.json'))) == 1, 'unexpected launched successor'
    c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=ORIGINAL)
    c.verify_gate()
    return first


def continuation(packet):
    c = modules()
    assert not (packet / 'status.json').exists(), 'automatic retry forbidden'
    c.base.command('sha256sum', '--check', '--quiet', 'inputs.sha256', cwd=packet)
    first = verify(c)
    previous = first
    last_rocks = c.OLD_ROCKS
    existing = json.loads((first / 'summary.json').read_text())
    reports = [dict(profile='C', root=str(first), arm='axiom-on', load_inserts_s=existing['load_inserts_s'],
                    phases=existing['phases'], complete=existing['complete'],
                    whole_process_resources=existing['whole_process_resources'])]
    try:
        for profile in c.GRIDS:
            child = c.profile_root(ORIGINAL, profile)
            c.configure(child, profile)
            streams = [existing['complete']['offered_stream_hash']] if profile == 'C' else []
            for arm in (['rocks', 'splinter'] if profile == 'C' else c.ORDER):
                c.base.completed(previous)
                if arm == 'rocks':
                    receipt = child / 'retired-rocks-scratch.json'
                    target = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                    if receipt.exists():
                        retired = json.loads(receipt.read_text())
                        assert retired['state'] == 'REMOVED' and retired['target'] == str(target)
                        assert retired['result_dir'] == str(last_rocks) and not target.exists()
                    else:
                        c.reclaim.OLD = last_rocks; c.reclaim.DATA = target
                        c.reclaim.main(receipt)
                    assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30
                result, identity = c.base.launch_arm(child, ORIGINAL / 'bundle', arm, previous)
                c.base.publish(packet, 'RUNNING', profile=profile, arm=arm, active=identity)
                c.base.wait_inactive(result, identity['unit'])
                c.base.publish(packet, 'REPORTING', profile=profile, arm=arm, result=str(result))
                report = c.report_offered.report(result, arm)
                reports.append(dict(profile=profile, **report)); streams.append(report['complete']['offered_stream_hash'])
                c.base.freeze(result, 'offered-analysis.sha256', [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
                previous = result
                if arm == 'rocks':
                    last_rocks = result
            assert len(set(streams)) == 1, 'request stream mismatch across engines'
        c.save(packet / 'comparison.json', reports)
        c.base.freeze(packet, 'comparison-results.sha256', [packet / 'comparison.json'])
        c.base.publish(packet, 'OFFERED_INITIAL_COMPLETE', comparison=str(packet / 'comparison.json'),
                       remaining='analyze curves, concurrency scaling, repetitions and later parent stages')
    except BaseException as error:
        c.base.publish(packet, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    c = modules(); first = verify(c)
    c.build_phases.no_measurement()
    assert shutil.disk_usage('/home/ubuntu').free >= 1474 * 2**20, 'root evidence headroom'
    marker = pathlib.Path(__file__).parent / 'resume-launch.json'
    assert not marker.exists(), 'already launched'
    packet = pathlib.Path(tempfile.mkdtemp(prefix='axiom-offered-resume.20260926.', dir='/home/ubuntu'))
    shutil.copy2(__file__, packet / 'resume_curves.py')
    unit = 'axiom-ycsb-offered-resume-' + packet.name.rsplit('.', 1)[1].replace('_', '-').lower() + '.service'
    config = dict(root=str(packet), unit=unit, original=str(ORIGINAL), completed_first=str(first),
                  no_stop_request=True, no_benchmark_retry=True, remaining='C Rocks/Splinter, mixed all3engines')
    c.save(packet / 'launch.json', config)
    c.base.freeze(packet, 'inputs.sha256', [packet / 'resume_curves.py', packet / 'launch.json',
                  ORIGINAL / 'status.json', first / 'summary.json', first / 'offered-analysis.sha256'])
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
                    '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
                    sys.executable, '-B', str(packet / 'resume_curves.py'), '--continue', str(packet)], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument('--launch', action='store_true')
    g.add_argument('--continue', dest='resume', type=pathlib.Path)
    a = p.parse_args()
    launch() if a.launch else continuation(a.resume.resolve())
