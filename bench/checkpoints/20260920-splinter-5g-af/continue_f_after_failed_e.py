#!/usr/bin/env python3
"""Verify the exact user-stopped E before its separately authorized fresh F.

Read-only. Never changes a result, stops a process, opens the database, or
accepts a replacement predecessor. The original campaign remains HALTED.
"""
import json
import pathlib
import subprocess
import sys

CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM')
E = CAMPAIGN / 'runs/E'
UNIT = 'axiom-ycsb-postload-splinter-5g-af-e-5b-20260920-zrzhi2FM.service'
CONTROLLER_UNIT = 'axiom-ycsb-splinter-5g-af-sweep-5b-20260920-zrzhi2FM.service'
REQUEST_FILE = 'stop-request-20260921T035049Z.json'
REQUEST_UTC = '2026-09-21T03:50:49Z'
STARTED_UTC = '2026-09-21T02:45:59Z'
IDENTITY = {'service_pid': '4046137', 'service_start_ticks': '36916122',
            'ycsb_pid': '4046301', 'ycsb_start_ticks': '36922638',
            'wrapper_pid': '4046298'}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_fields(status, request, campaign, partial):
    require(status.get('unit') == UNIT and status.get('result_dir') == str(E)
            and status.get('started_utc') == STARTED_UTC
            and all(status.get(k) == v for k, v in IDENTITY.items()),
            'wrong E identity; never authorize a replacement')
    require(status.get('state') == 'FAILED' and status.get('exit') == '143'
            and status.get('permission_restore') == 'PASS'
            and status.get('finished_utc') == '2026-09-21T03:51:04Z'
            and status.get('validation') != 'PASS', 'E is not the stopped failed arm')
    require(request.get('request_received_utc') == REQUEST_UTC
            and request.get('unit') == UNIT
            and request.get('status_file') == str(E / 'tracked-service.status')
            and request.get('started_utc') == STARTED_UTC
            and request.get('expected_main_pid') == int(IDENTITY['service_pid'])
            and request.get('expected_service_start_ticks') == int(IDENTITY['service_start_ticks'])
            and request.get('expected_ycsb_pid') == int(IDENTITY['ycsb_pid'])
            and request.get('expected_ycsb_start_ticks') == int(IDENTITY['ycsb_start_ticks'])
            and request.get('expected_wrapper_pid') == int(IDENTITY['wrapper_pid'])
            and request.get('controller_unit') == CONTROLLER_UNIT
            and request.get('controller_pid') == 3987638
            and STARTED_UTC <= REQUEST_UTC <= status['finished_utc'],
            'stop request is not bound to this E')
    require(campaign.get('state') == 'HALTED' and campaign.get('active_arm') == 'E'
            and campaign.get('controller_pid') == 3987638
            and campaign.get('unit') == UNIT
            and campaign.get('result_dir') == str(E)
            and set(campaign.get('completed', {})) == set('ABCD'),
            'original sweep must remain halted at failed E with A-D preserved')
    require(partial.get('result') == 'FAILED_INCOMPLETE_NO_PROGRESS'
            and partial.get('completed_transactions') == 89842956
            and partial.get('requested_transactions') == 200000000
            and partial.get('final_workload_throughput_txn_s') is None,
            'failed partial measurement was lost or relabeled as success')


def verify():
    # Reuse the frozen campaign's exact completed-arm and qualification gates.
    sys.path.insert(0, str(CAMPAIGN))
    import controller
    status = controller.fields(E / 'tracked-service.status')
    request = json.loads((E / REQUEST_FILE).read_text())
    state = json.loads((CAMPAIGN / 'campaign-status.json').read_text())
    partial = json.loads((E / 'partial-failure.json').read_text())
    check_fields(status, request, state, partial)
    for unit in (UNIT, CONTROLLER_UNIT):
        require(controller.live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'},
                'old service/controller is still active')
    for pid in (4046137, 4046301, 4046298, 3987638):
        require(not pathlib.Path('/proc', str(pid)).exists(), 'old PID still present')
    for root, manifest in ((CAMPAIGN, 'campaign-inputs.sha256'),
                           (CAMPAIGN, 'baselines.sha256'),
                           (E, 'input.sha256'), (E, 'manifest.sha256'),
                           (E, 'failed-results.sha256'),
                           (CAMPAIGN / 'qualification', 'fresh-results.sha256')):
        subprocess.run(['sha256sum', '--check', '--quiet', manifest], cwd=root, check=True)
    qualification = json.loads((CAMPAIGN / 'qualification/fresh-result.json').read_text())
    require(qualification.get('validation') == 'PASS'
            and qualification.get('qualification_only') is True
            and qualification.get('run_clients') == 96
            and qualification.get('cache_mib') == 5120
            and set(qualification.get('arms', {})) == set('ABCDEF'),
            'original native qualifications are missing')
    for letter in 'ABCD':
        root = CAMPAIGN / 'runs' / letter
        unit = f'axiom-ycsb-postload-splinter-5g-af-{letter.lower()}-5b-20260920-zrzhi2FM.service'
        controller.verify_completed(root, unit, letter)
        subprocess.run(['sha256sum', '--check', '--quiet', 'comparison-results.sha256'],
                       cwd=root, check=True)
    print('Exact E stopped/failed; A-D preserved; fresh unchanged F authorized.')


if __name__ == '__main__':
    verify()
