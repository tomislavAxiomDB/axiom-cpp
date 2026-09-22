#!/usr/bin/env python3
"""Revalidate the unchanged completed native run under an authorized RSS override.

Never launch/stop a benchmark, modify original frozen inputs, or delete payloads.
The original worker's superseded RSS check is retained, not hidden. All native
counts, errors, cleanup, I/O configuration and memory measurements still pass
the complete workload validator before a result is published.
"""
import argparse
import datetime
import json
import os
import pathlib
import re
import shutil
import stat
import subprocess
import time

import campaign_bftree as campaign
from run_bftree import digest, put_json, require, stamp, status, ticks
from validate_bftree import HEADROOM_MEMORY_PROFILE, check
from watchdog_headroom_bftree import check_initial, validate_receipt


def terminal_result(tracked, timing, text, receipt):
    require(tracked.get('native_exit') == '0', 'native did not exit successfully')
    require(re.findall(r'^\s*Exit status: ([0-9]+)$', timing, re.M) == ['0'], 'native time exit status')
    hwm = re.findall(r'^\s*Maximum resident set size \(kbytes\): ([0-9]+)$', timing, re.M)
    require(len(hwm) == 1 and 0 < int(hwm[0]) * 1024 <= receipt['rss_limit_bytes'], 'authorized RSS exceeded/missing')
    if tracked['state'] == 'FAILED':
        require(tracked.get('error') == "RuntimeError('process RSS/HWM exceeded budget')" and
                int(hwm[0]) * 1024 > receipt['original_rss_limit_bytes'],
                'failure is not exclusively the superseded post-exit RSS policy')
        original_outcome = 'SUPERSEDED_RSS_POLICY_CHECK'
    else:
        require(tracked['state'] == 'EXITED' and tracked.get('validation') == 'PASS' and
                tracked.get('exit') == '0', 'original worker did not complete')
        original_outcome = 'PASS_ORIGINAL_CEILING'
    require('BFTREE_STATS ' in text and not re.search(
        r'panicked at|BFTREE_UNCLEAN_CLOSE|BFTREE_GATE_FAILED|_FAILED: Count=[1-9]', text),
        'native correctness/completion failure')
    metrics = dict(re.findall(r'^((?:Load|Run) (?:runtime\(sec\)|throughput\(ops/sec\)|operations\(ops\)|cleanup\(sec\))): (\S+)$', text, re.M))
    return dict(label='run', exit=0, hwm_kib=int(hwm[0]), metrics=metrics), original_outcome


def finalize(root, bundle, receipt):
    arm = root / 'runs/A'
    campaign.verify_hashes(root, 'campaign-inputs.sha256')
    campaign.verify_hashes(arm, 'input.sha256')
    campaign.verify_hashes(bundle, 'finalizer-inputs.sha256')
    plan = json.loads((root / 'campaign.json').read_text())
    original_spec = json.loads((arm / 'spec.json').read_text())
    tracked = campaign.fields(arm / 'tracked-service.status')
    validate_receipt(receipt, root, plan, original_spec, tracked)
    require(digest(root / 'campaign.json') == receipt['campaign_sha256'] and
            digest(arm / 'spec.json') == receipt['spec_sha256'], 'original provenance changed')
    live = campaign.live(original_spec['unit'])
    require(live['MainPID'] == '0' and live['ActiveState'] in ('inactive', 'failed'), 'arm still active')
    for name in ('service', 'ycsb', 'wrapper'):
        require(not campaign.same_process(tracked[name + '_pid'], tracked[name + '_start_ticks']),
                'original process remains live')
    timing = (arm / 'run-time.log').read_text()
    text = (arm / 'run.log').read_text()
    result, original_outcome = terminal_result(tracked, timing, text, receipt)
    scratch = pathlib.Path(original_spec['database']).parent
    campaign.validate_scratch(original_spec, scratch)
    storage = {}
    for path in scratch.iterdir():
        info = path.stat(follow_symlinks=False)
        require(stat.S_ISREG(info.st_mode), 'unexpected non-file payload')
        storage[path.name] = dict(bytes=info.st_size, allocated_bytes=info.st_blocks * 512,
                                  inode=info.st_ino, device=info.st_dev)
    summary = dict(validation='PASS', kind='workload', durability=original_spec['durability'],
                   steps=[result], storage=storage, finished_utc=stamp(), scope='5B_WORKLOAD',
                   original_runner_outcome=original_outcome, original_root=str(arm))
    effective = dict(original_spec, memory_profile=HEADROOM_MEMORY_PROFILE,
                     rss_limit_bytes=receipt['rss_limit_bytes'])
    require({k for k in effective if effective[k] != original_spec[k]} ==
            {'memory_profile', 'rss_limit_bytes'}, 'changed native workload specification')
    put_json(bundle / 'spec.json', effective)
    put_json(bundle / 'original-spec.json', original_spec)
    for name in ('run.log', 'run-time.log', 'native-io-load.json', 'native-io-run.json',
                 'memory-summary.json', 'workload.properties'):
        shutil.copy2(arm / name, bundle / name)
    shutil.copy2(arm / 'tracked-service.status', bundle / 'original-runner.status')
    # The validator only needs timer slack from this metadata; preserve the
    # entire original status separately, including any old-ceiling rejection.
    status(bundle, timer_slack_ns=tracked['timer_slack_ns'])
    validated = check(bundle, verify_hashes=False, summary_override=summary)
    put_json(bundle / 'summary.json', summary)
    put_json(bundle / 'WORKLOAD-VALIDATION.json', validated)
    status(bundle, state='EXITED', exit=0, validation='PASS', finished_utc=stamp())
    campaign.publish(bundle, 'COMPLETE', original_root=str(arm), native_buffer_bytes=effective['buffer_bytes'],
        effective_rss_limit_bytes=effective['rss_limit_bytes'], original_runner_outcome=original_outcome,
        hwm_kib=result['hwm_kib'], metrics=validated['metrics'])
    campaign.hashes(bundle, 'completed-results.sha256', sorted(p for p in bundle.iterdir() if p.is_file()))
    require(check(bundle) == validated, 'frozen override validation changed')
    return validated


def wait(root):
    bundle = pathlib.Path(__file__).resolve().parent
    require(bundle == root / 'rss80-result', 'not frozen finalizer')
    receipt = json.loads((bundle / 'authorization.json').read_text())
    arm, plan, spec, tracked = check_initial(root, receipt)
    unit = 'axiom-ycsb-native-calibration-bftree-final80-' + plan['tag'] + '.service'
    require(campaign.live(unit) == {'MainPID': str(os.getpid()), 'ActiveState': 'active'}, 'finalizer ownership')
    campaign.verify_hashes(bundle, 'finalizer-inputs.sha256')
    status(bundle, state='RUNNING', unit=unit, service_scope='system', result_dir=bundle,
           service_pid=os.getpid(), service_start_ticks=ticks(os.getpid()), started_utc=stamp())
    campaign.publish(bundle, 'WAITING_FOR_NATIVE_COMPLETION', arm=str(arm), rss_limit_bytes=receipt['rss_limit_bytes'])
    deadline = datetime.datetime.fromisoformat(tracked['started_utc'].replace('Z', '+00:00')).timestamp() + campaign.TIMEOUT + 60
    while True:
        live = campaign.live(spec['unit'])
        if live['MainPID'] == '0' and live['ActiveState'] in ('inactive', 'failed'):
            finalize(root, bundle, receipt)
            return
        require(live['MainPID'] == tracked['service_pid'], 'arm replaced')
        require(time.time() < deadline, 'finalization deadline exceeded')
        time.sleep(5)


def prepare(root):
    receipt_path = root / 'watchdog80g/authorization.json'
    receipt = json.loads(receipt_path.read_text())
    arm, plan, spec, tracked = check_initial(root, receipt)
    bundle = root / 'rss80-result'
    bundle.mkdir()
    source = pathlib.Path(__file__).resolve().parent
    for name in ('finalize_headroom_bftree.py', 'watchdog_headroom_bftree.py',
                 'campaign_bftree.py', 'run_bftree.py', 'validate_bftree.py'):
        shutil.copy2(source / name, bundle / name)
    shutil.copy2(receipt_path, bundle / 'authorization.json')
    campaign.hashes(bundle, 'finalizer-inputs.sha256', sorted(bundle.iterdir()))
    unit = 'axiom-ycsb-native-calibration-bftree-final80-' + plan['tag'] + '.service'
    launch = campaign.service_command(unit, bundle, [bundle / 'finalize_headroom_bftree.py', 'wait', root], campaign.TIMEOUT)
    put_json(bundle / 'launch.json', dict(argv=launch))
    subprocess.run(launch, check=True)
    print(json.dumps(dict(root=str(bundle), unit=unit, native_pid=tracked['ycsb_pid'])))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('prepare', 'wait'))
    parser.add_argument('root', type=pathlib.Path)
    args = parser.parse_args()
    (prepare if args.action == 'prepare' else wait)(args.root.resolve())
