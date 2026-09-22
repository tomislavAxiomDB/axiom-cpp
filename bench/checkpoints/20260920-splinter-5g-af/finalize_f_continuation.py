#!/usr/bin/env python3
"""Detached observer: validate F and preserve E as failed, never launch an engine."""
import argparse
import importlib.util
import json
import os
import pathlib
import subprocess
import time

CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM')
ROOT = CAMPAIGN / 'f-continuation'
F = CAMPAIGN / 'runs/F'
UNIT = 'axiom-ycsb-splinter-5g-f-continuation-20260921-zrzhi2FM.service'
F_UNIT = 'axiom-ycsb-postload-splinter-5g-af-f-5b-20260920-zrzhi2FM.service'
F_IDENTITY = {'service_pid': '4063457', 'service_start_ticks': '37325639',
              'ycsb_pid': '4063626', 'ycsb_start_ticks': '37332167',
              'wrapper_pid': '4063623', 'started_utc': '2026-09-21T03:54:14Z'}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def now():
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def live(unit):
    return dict(line.split('=', 1) for line in subprocess.check_output([
        'systemctl', '--user', 'show', unit, '-p', 'ActiveState', '-p', 'MainPID'], text=True).splitlines())


def check_f_identity(status):
    require(status.get('unit') == F_UNIT and status.get('result_dir') == str(F)
            and all(status.get(k) == v for k, v in F_IDENTITY.items())
            and status.get('workload_letter') == 'F'
            and status.get('records') == '5000000000'
            and status.get('operations') == '1000000000'
            and status.get('threads') == '96'
            and status.get('cache_bytes') == '5368709120', 'F identity/configuration changed')


def original():
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=F, check=True)
    spec = importlib.util.spec_from_file_location('exact_failed_e_gate', F / 'verify_predecessor.py')
    gate = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gate)
    gate.verify()
    import controller  # The exact frozen original module, loaded by the E gate.
    return controller


def verified_f():
    controller = original()
    check_f_identity(fields(F / 'tracked-service.status'))
    status, summary = controller.verify_completed(F, F_UNIT, 'F')
    return controller, summary


def check_complete():
    """Read-only prerequisite for later builds, including observer exit."""
    result = json.loads((ROOT / 'result.json').read_text())
    require(result.get('state') == 'COMPLETE_WITH_FAILED_E'
            and set(result.get('completed', {})) == set('ABCDF')
            and set(result.get('failed', {})) == {'E'}
            and result['failed']['E']['result'] == 'FAILED_INCOMPLETE_NO_PROGRESS'
            and result['failed']['E']['final_workload_throughput_txn_s'] is None,
            'continuation must preserve failed E, never six successes')
    observer = json.loads((ROOT / 'status.json').read_text())
    require(observer.get('state') == 'COMPLETE_WITH_FAILED_E' and observer.get('unit') == UNIT
            and isinstance(observer.get('pid'), int) and observer['pid'] > 1
            and live(UNIT) == {'ActiveState': 'inactive', 'MainPID': '0'}
            and not pathlib.Path('/proc', str(observer['pid'])).exists(), 'observer not fully exited')
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256', 'completed-results.sha256'],
                   cwd=ROOT, check=True)
    verified_f()
    subprocess.run(['sha256sum', '--check', '--quiet', 'comparison-results.sha256'], cwd=F, check=True)
    return result


def main():
    require(pathlib.Path(__file__).resolve().parent == ROOT, 'run only the frozen observer')
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=ROOT, check=True)
    require(live(UNIT) == {'ActiveState': 'active', 'MainPID': str(os.getpid())}, 'observer identity')
    require(not (ROOT / 'status.json').exists(), 'observer cannot silently resume/retry')
    original()
    identity = {'unit': UNIT, 'pid': os.getpid(), 'started_utc': now(),
                'start_ticks': pathlib.Path('/proc/self/stat').read_text().split(') ', 1)[1].split()[19],
                'f_unit': F_UNIT, 'f_identity': F_IDENTITY, 'failed_arm': 'E'}

    def publish(state, **extra):
        row = dict(identity, state=state, updated_utc=now(), **extra)
        temp = ROOT / 'status.json.tmp'
        temp.write_text(json.dumps(row, indent=2) + '\n')
        temp.replace(ROOT / 'status.json')
        print(json.dumps(row), flush=True)

    try:
        while live(F_UNIT)['ActiveState'] in ('active', 'activating', 'deactivating'):
            check_f_identity(fields(F / 'tracked-service.status'))
            publish('WAITING_FOR_F_COMPLETION')
            time.sleep(15)
        controller, summary = verified_f()
        plan = json.loads((CAMPAIGN / 'campaign.json').read_text())
        comparisons = controller.compare(plan, 'F', F, summary)
        completed = json.loads((CAMPAIGN / 'campaign-status.json').read_text())['completed']
        completed['F'] = {'result': str(F), 'validation': 'PASS', 'metrics': summary['metrics'],
                          'comparisons': comparisons}
        failed = json.loads((CAMPAIGN / 'runs/E/partial-failure.json').read_text())
        result = {'state': 'COMPLETE_WITH_FAILED_E', 'finished_utc': now(),
                  'completed': completed, 'failed': {'E': failed},
                  'stop_request_utc': '2026-09-21T03:50:49Z',
                  'note': 'All requested arms attempted; E failed/stopped, never a full E score.'}
        with (ROOT / 'result.json').open('x') as out:
            json.dump(result, out, indent=2)
            out.write('\n')
        publish('COMPLETE_WITH_FAILED_E')
        names = ['result.json', 'status.json', '../runs/F/completed-results.sha256',
                 '../runs/F/comparison-results.sha256', '../runs/E/failed-results.sha256']
        output = subprocess.check_output(['sha256sum', *names], cwd=ROOT, text=True)
        with (ROOT / 'completed-results.sha256').open('x') as out:
            out.write(output)
    except Exception as error:
        publish('FAILED', error=str(error))
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    if args.check:
        print(json.dumps(check_complete()))
    else:
        main()
