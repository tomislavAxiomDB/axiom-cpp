#!/usr/bin/env python3
"""Continue ONLY the requested 4x/8x after a proven 1x postprocessor false failure.

The original packet, failed checker, status and manifests are never modified.
Native success, original validation, identity, hashes and a stricter corrected
fold checker must all pass. No engine edits, stopped-run override or retries.
"""
import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import time
import uuid

import controller as c
from verify_fold_policy import analyze

HERE = pathlib.Path(__file__).resolve().parent


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def revalidate(directory, unit):
    directory = pathlib.Path(directory)
    c.require(directory.is_dir() and directory.resolve() == directory and not directory.is_symlink(),
              'aliased predecessor')
    status = c.fields(directory / 'tracked-service.status')
    c.require(status.get('unit') == unit and status.get('result_dir') == str(directory) and
              status.get('state') == 'EXITED' and status.get('exit') == '1' and
              status.get('validation') == 'FAIL' and status.get('permission_restore') == 'PASS',
              'not the expected completed postprocessing failure')
    c.require(c.live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'predecessor active')
    for key in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        c.require(status.get(key, '').isdigit() and int(status[key]) > 0 and
                  not pathlib.Path('/proc', status[key]).exists(), 'predecessor process present')
    for key in ('service_start_ticks', 'ycsb_start_ticks'):
        c.require(status.get(key, '').isdigit() and int(status[key]) > 0, 'missing identity')
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        c.command('sha256sum', '-c', name, cwd=directory)
    c.require(re.findall(r'^\s*Exit status: (\d+)\s*$',
              (directory / 'time.log').read_text(), re.M) == ['0'], 'native process did not succeed')
    summary = json.loads((directory / 'summary.json').read_text())
    c.require(summary['validation'] == 'PASS' and summary['records'] == 5_000_000_000 and
              summary['transactions'] == 1_000_000_000 and summary['workload'] == 'A' and
              summary['cache_capacity_bytes'] == 65536 and not summary['wal_enabled'],
              'original benchmark validation did not pass')
    # Reproduce the exact old-checker failure against its immutable inputs.
    old = subprocess.run(['python3', str(directory/'verify_fold_policy.py'),
                          str(directory/'run.log')], text=True, capture_output=True)
    c.require(old.returncode == 1 and old.stderr.rstrip().endswith(
              'ValueError: uncommitted or unclaimed fold'), 'different checker failure')
    service = (directory/'service.log').read_text()
    c.require(service.count('ValueError: uncommitted or unclaimed fold') == 1 and
              service.count('Traceback (most recent call last):') == 1,
              'additional postprocessing failure')
    policy = analyze((directory/'run.log').read_text())
    c.require(policy['preallocation_retries'] > 0 and policy['committed'] > 0,
              'not the diagnosed retry-counting error')
    proof = dict(validation='PASS', result=str(directory), native_exit=0,
                 original_service_exit=1, original_validation='FAIL', identity=status,
                 corrected_policy=policy, original_checker_sha256=sha(directory/'verify_fold_policy.py'),
                 corrected_checker_sha256=sha(HERE/'verify_fold_policy.py'),
                 original_completed_manifest_sha256=sha(directory/'completed-results.sha256'),
                 original_status_sha256=sha(directory/'tracked-service.status'))
    # Regex group tuples become JSON arrays in the frozen attestation. Compare
    # canonical JSON-shaped values when this proof is recomputed before launch.
    return status, summary, json.loads(json.dumps(proof))


def verify_proof(directory, unit):
    config = json.loads((HERE/'campaign.json').read_text())
    c.require(str(directory) == config['revalidated_predecessor'] and
              unit == config['revalidated_predecessor_unit'], 'wrong revalidation target')
    c.command('sha256sum', '-c', 'campaign-inputs.sha256', cwd=HERE)
    status, summary, proof = revalidate(directory, unit)
    c.require(proof == json.loads((HERE/'predecessor-revalidation.json').read_text()),
              'revalidation evidence changed')
    return status, summary


def runner_with_revalidation(text, verifier):
    old = '''        [[ $(field "$prior_status" state) == EXITED &&
           $(field "$prior_status" exit) == 0 &&
           $(field "$prior_status" validation) == PASS ]] || fail predecessor-incomplete ;;'''
    new = '''        if [[ $(field "$prior_status" state) == EXITED &&
              $(field "$prior_status" exit) == 0 &&
              $(field "$prior_status" validation) == PASS ]]; then :
        else
            python3 "''' + str(verifier) + '''" --verify-predecessor "$predecessor" "$prior_unit" || fail predecessor-incomplete
        fi ;;'''
    c.require(text.count(old) == 1, 'changed predecessor guard template')
    return text.replace(old, new)


def prepare(old_root):
    old_root = old_root.resolve()
    state = json.loads((old_root/'campaign-status.json').read_text())
    config = json.loads((old_root/'campaign.json').read_text())
    c.require(state['state'] == 'HALTED' and state['active_arm'] == '1x' and
              not state['completed'] and not (old_root/'runs/4x').exists() and
              not (old_root/'runs/8x').exists(), 'old queue not halted at initial 1x')
    c.require(c.live(config['unit']) == {'MainPID':'0', 'ActiveState':'inactive'},
              'old controller still active')
    c.command('sha256sum', '-c', 'campaign-inputs.sha256', cwd=old_root)
    predecessor = old_root/'runs/1x'
    status, summary, proof = revalidate(predecessor, state['unit'])
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-v39-sweep-continuation.', dir='/home/ubuntu'))
    (root/'runs').mkdir()
    for name in ('arm.py', 'controller.py', 'runner.sh', 'progress.py', 'validate.py',
                 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh', 'source-commit.txt',
                 'gates.log', 'compare_fold_policy.py', 'analyze_ycsb_interval.py'):
        shutil.copy2(old_root/name, root/name)
    for name in ('continue_sweep.py', 'verify_fold_policy.py'):
        shutil.copy2(HERE/name, root/name)
    for name in ('source.tar.gz', 'ycsb'):
        os.link(old_root/name, root/name)
    config.update(tag=uuid.uuid4().hex[:8], continued_from=str(old_root),
                  revalidated_predecessor=str(predecessor), revalidated_predecessor_unit=status['unit'])
    config['unit'] = f"axiom-ycsb-v39-pipeline-sweep-5b-20260922-{config['tag']}.service"
    c.write_new(root/'campaign.json', json.dumps(config, indent=2)+'\n')
    c.write_new(root/'predecessor-revalidation.json', json.dumps(proof, indent=2)+'\n')
    c.write_new(root/'tool-source-commit.txt', c.command('git','rev-parse','HEAD',cwd=HERE)+'\n')
    names = sorted(p.name for p in root.iterdir() if p.is_file())
    c.write_new(root/'campaign-inputs.sha256', c.command('sha256sum',*names,cwd=root)+'\n')
    print(json.dumps(dict(root=str(root), unit=config['unit'], predecessor=str(predecessor)), indent=2))


def run():
    c.ROOT = HERE
    config = json.loads((HERE/'campaign.json').read_text())
    c.validate_plan(config)
    c.require(c.live(config['unit'])['MainPID'] == str(os.getpid()), 'controller identity')
    c.require(not (HERE/'campaign-status.json').exists(), 'no automatic retry')
    predecessor = pathlib.Path(config['revalidated_predecessor'])
    prior, summary = verify_proof(predecessor, config['revalidated_predecessor_unit'])
    comparisons = c.compare_completed(config, '1x', predecessor)
    completed = {'1x': dict(result=str(predecessor), metrics=summary['metrics'],
                           comparisons=comparisons, validation='PASS_AFTER_CHECKER_CORRECTION')}
    active = {}
    try:
        for arm in ('4x', '8x'):
            if arm == '4x':
                prior, _ = verify_proof(predecessor, prior['unit'])
            else:
                prior, _ = c.verify_completed(predecessor, prior['unit'])
            result, unit = c.prepare_arm(config, arm, predecessor, prior)
            # Before launch, freeze the additional proof guard and manifest it.
            runner = result/'runner.sh'
            runner.write_text(runner_with_revalidation(runner.read_text(), HERE/'continue_sweep.py'))
            c.command('bash','-n',str(runner))
            manifest = result/'input.sha256'
            names = [line.split(None,1)[1] for line in manifest.read_text().splitlines()]
            manifest.write_text(c.command('sha256sum',*names,str(HERE/'campaign-inputs.sha256'),
                                          str(HERE/'continue_sweep.py'),cwd=result)+'\n')
            active = dict(active_arm=arm, result_dir=str(result), unit=unit,
                          tracked_status=str(result/'tracked-service.status'))
            c.publish('LAUNCHING', completed=completed, **active)
            c.launch_arm(result, unit)
            while True:
                system = c.live(unit)
                if system['ActiveState'] not in ('active','activating','deactivating'):
                    break
                progress = {}
                status_path = result/'tracked-service.status'
                if status_path.exists():
                    status = c.fields(status_path)
                    if 'service_pid' in status:
                        c.require(status.get('unit') == unit and
                                  system['MainPID'] in ('0',status['service_pid']), 'child identity changed')
                        progress = json.loads(c.command('python3', str(result/'progress.py')))
                c.publish('RUNNING', completed=completed, progress=progress, **active)
                time.sleep(15)
            prior, summary = c.verify_completed(result, unit, arm)
            comparisons = c.compare_completed(config, arm, result)
            completed[arm] = dict(result=str(result), metrics=summary['metrics'],
                                 comparisons=comparisons, validation='PASS')
            predecessor = result
        c.publish('COMPLETE', completed=completed)
    except Exception as exc:
        c.publish('HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--prepare', type=pathlib.Path)
    action.add_argument('--verify-predecessor', nargs=2)
    action.add_argument('--run', action='store_true')
    args = parser.parse_args()
    if args.prepare: prepare(args.prepare)
    elif args.verify_predecessor: verify_proof(*args.verify_predecessor)
    else: run()
