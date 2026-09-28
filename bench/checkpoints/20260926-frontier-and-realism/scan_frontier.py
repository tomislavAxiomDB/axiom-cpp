#!/usr/bin/env python3
"""Deferred E endpoint using already-qualified cache-frontier binaries."""
import argparse
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import frontier_inputs as settings
import build_frontier as build
import qualify_frontier as qualification
import validate_offered

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
PREDECESSOR = pathlib.Path('/home/ubuntu/axiom-variable-records.20260926.pnlth5cv')
NATIVE = pathlib.Path('/home/ubuntu/axiom-frontier-build.mrcqggdj')
FRONTIER = pathlib.Path('/home/ubuntu/axiom-cache-frontier.20260926.mrcqggdj')
CAPACITIES = {'baseline': {'axiom': 65536, 'rocks': 65536, 'splinter': 6 * 2**30},
              **settings.CACHE_BYTES}
RATES = [25000, 50000, 100000, 150000, 200000]
QUAL_SCHEDULE, QUAL_RATES = 'E:2000,E:2000,E:2000', [500, 2000, 500]
OWN = ('scan_frontier.py', 'test_scan_frontier.py', 'SCAN-FRONTIER.md', 'frontier_inputs.py',
       'build_frontier.py', 'rocks_cache_config.py', 'qualify_frontier.py')


def configure(root, point):
    c.GRIDS = {'E': RATES}
    settings.CACHE_BYTES = CAPACITIES
    settings.configure(root, 'E', point)
    if point == 'baseline':
        old = c.inputs.rocks_runner
        def rocks(r):
            text = c.inputs.replace_once(old(r), 'rocksdb.cache_shard_bits=6', 'rocksdb.cache_shard_bits=0')
            return c.inputs.replace_once(text, '--cache-shard-bits 6', '--cache-shard-bits 0')
        c.inputs.rocks_runner = rocks


def qualification_config(root, scratch, engine):
    settings.CACHE_BYTES = CAPACITIES
    dest, props = qualification.config(root, scratch, 'baseline', engine, 'offered')
    props.update({'phase.schedule': QUAL_SCHEDULE, 'offered.rates': ','.join(map(str, QUAL_RATES)),
                  'phase.output': str(dest / 'phases.jsonl')})
    if engine == 'rocks': props['rocksdb.cache_shard_bits'] = '0'
    return dest, props


def predecessor_complete():
    assert json.loads((PREDECESSOR / 'status.json').read_text())['state'] == 'VARIABLE_EQUAL_MEAN_COMPLETE'
    c.base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=PREDECESSOR)
    reports = json.loads((PREDECESSOR / 'comparison.json').read_text())
    assert len(reports) == 12
    for report in reports:
        c.base.completed(pathlib.Path(report['root']))
        assert all(p['generator_qualified'] for p in report['phases'])
    return reports


def qualify(root):
    predecessor_complete(); build.support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build.support.no_measurement()
        c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=NATIVE)
        bundle = root / 'bundle'; (bundle / 'bin').mkdir(parents=True)
        result = json.loads((NATIVE / 'build-result.json').read_text())
        for name in result['binaries']: os.link(NATIVE / 'bin' / name, bundle / 'bin' / name)
        shutil.copy2(NATIVE / 'build-result.json', bundle / 'build-result.json')
        shutil.copy2(NATIVE / 'qualification-result.json', bundle / 'inherited-cache-qualification.json')
        output = bundle / 'scan-qualification'; output.mkdir()
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-scan-qualification.', dir='/mnt/nvme1'))
        c.save(output / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
        hashes, gates = [], {}
        for engine in ('axiom', 'rocks', 'splinter'):
            dest, props = qualification_config(output, scratch, engine); dest.mkdir()
            path = dest / 'properties.txt'
            path.write_text(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
            binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
            argv = [str(bundle / 'bin' / engine), '-db', binding, '-P', str(path), '-load', '-run']
            arm_env = dict(env)
            if engine == 'axiom': arm_env.update(qualification.properties(c.PREVIOUS / 'environment.txt'))
            c.save(dest / 'command.json', argv)
            c.save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
            c.base.publish(output, 'QUALIFYING_E', engine=engine, result=str(dest))
            with (dest / 'run.log').open('x') as out:
                process = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                c.save(dest / 'process.json', dict(pid=process.pid, started_utc=c.base.utc(),
                    start_ticks=pathlib.Path('/proc', str(process.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                assert process.wait() == 0, dest
            data = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, QUAL_SCHEDULE, 96, QUAL_RATES)
            assert all(p['generator_qualified'] for p in data['phases'])
            data['native'] = validate_offered.native.check_native((dest / 'run.log').read_text(), engine,
                False, engine == 'axiom', data, cache_bytes=CAPACITIES['baseline'][engine],
                cache_shard_bits=0 if engine == 'rocks' else None)
            c.save(dest / 'summary.json', data); hashes.append(data['complete']['offered_stream_hash'])
            gates[engine] = 'PASS'
        assert len(set(hashes)) == 1
        c.save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
            inherited_build=str(NATIVE), scope='new offered E shape; original cache/native content gates reused'))
        c.base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
        return bundle


def child_path(root, point):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    return root / f'{point}-e.{point}-e-{tag}'


def freeze_packet(root):
    for name in c.SUPPORT: shutil.copy2(c.TOOLS / name, root / name)
    for name in c.OWN: shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    for name in OWN: shutil.copy2(HERE / name, root / name)
    shutil.copytree(FRONTIER / 'helpers', root / 'helpers')
    for point in CAPACITIES:
        child = child_path(root, point); (child / 'runs').mkdir(parents=True)
        for name in (*c.SUPPORT, *c.OWN): os.link(root / name, child / name)
        os.link(root / 'offered_progress.py', child / 'phase_progress.py')
        os.link(root / 'SCAN-FRONTIER.md', child / 'TRANSITIONS.md')
        c.save(child / 'profile.json', dict(profile='E', rates=RATES, point=point,
            cache_bytes=CAPACITIES[point], workers=96, load_workers=16, seed=c.SEED,
            records=5000000000, parent=str(root)))
        c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))


def continue_campaign(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        c.base.publish(root, 'WAITING_FOR_VARIABLE_RECORDS', predecessor=str(PREDECESSOR),
                       no_device_lock=True, no_benchmark_started=True)
        while True:
            state = json.loads((PREDECESSOR / 'status.json').read_text())
            if state['state'] == 'HALTED':
                raise RuntimeError('variable predecessor halted; no automatic retry or skipped gate')
            if state['state'] == 'VARIABLE_EQUAL_MEAN_COMPLETE': break
            time.sleep(30)
        predecessors = predecessor_complete()
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        previous = pathlib.Path(predecessors[-1]['root'])
        last_rocks = pathlib.Path(next(r['root'] for r in reversed(predecessors) if r['arm'] == 'rocks'))
        c.base.publish(root, 'QUALIFYING_E_SHAPE', predecessor=str(previous))
        bundle = qualify(root)
        assert shutil.disk_usage(root).free >= 1774 * 2**20, 'scan queue evidence headroom'
        reports, stream_hash = [], None
        for point in CAPACITIES:
            child = child_path(root, point); configure(child, point)
            for arm in c.ORDER:
                c.base.completed(previous)
                if arm == 'rocks':
                    c.reclaim.OLD = last_rocks
                    c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                    c.reclaim.main(child / 'retired-rocks-scratch.json')
                    assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
                result, identity = c.base.launch_arm(child, bundle, arm, previous, support_root=root / 'helpers')
                c.base.publish(root, 'RUNNING', point=point, profile='E', arm=arm, active=identity)
                c.base.wait_inactive(result, identity['unit'])
                c.base.publish(root, 'REPORTING', point=point, profile='E', arm=arm, result=str(result))
                report = c.report_offered.report(result, arm)
                assert all(p['generator_qualified'] for p in report['phases'])
                actual_hash = report['complete']['offered_stream_hash']
                if stream_hash is None: stream_hash = actual_hash
                assert stream_hash == actual_hash, 'offered E stream changed across arms'
                c.base.freeze(result, 'offered-analysis.sha256',
                              [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
                reports.append(dict(point=point, profile='E', **report))
                previous = result
                if arm == 'rocks': last_rocks = result
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'SCAN_CACHE_FRONTIER_COMPLETE', comparison=str(root / 'comparison.json'),
            remaining='scan-length/mix sensitivity; missing keys; MixGraph; aging; correctness; repetitions')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'scan-frontier-launch.json'
    assert not marker.exists(), 'already submitted; no duplicate successor'
    assert json.loads((PREDECESSOR / 'status.json').read_text())['state'] != 'HALTED'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-scan-frontier.20260926.', dir='/home/ubuntu'))
    freeze_packet(root)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-scan-frontier-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor=str(PREDECESSOR), native=str(NATIVE),
        cache_bytes=CAPACITIES, rates=RATES, order=c.ORDER, no_stop_request=True,
        authorization='comprehensive evaluation Stage4 scan endpoint; continuation2026-09-26',
        parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    for name in ('test_scan_frontier.py', 'test_offered_tools.py'):
        with (root / (name + '.log')).open('x') as out:
            subprocess.run([sys.executable, '-B', root / name], stdout=out, stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'scan_frontier.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    launch() if args.launch else continue_campaign(args.resume.resolve())
