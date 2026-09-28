#!/usr/bin/env python3
"""Common-driver build after the exact current Rocks32 run; no engine changes."""
import json
import pathlib
import build_variable as common

PREDECESSOR = pathlib.Path('/home/ubuntu/axiom-offered-workers.20260926.qkfq2w78/w32-m1.w32-m1-qkfq2w78/runs/rocks-w32-m1-qkfq2w78')
PRIORITY = pathlib.Path('/home/ubuntu/axiom-mixgraph-priority.20260926.19uswmyx')
DEFERRED_UNITS = (
    'axiom-ycsb-offered-workers-qkfq2w78.service', 'axiom-ycsb-cache-frontier-mrcqggdj.service',
    'axiom-ycsb-variable-records-pnlth5cv.service', 'axiom-ycsb-scan-frontier-wycutoc4.service',
    'axiom-ycsb-missing-gets-hupxcxe5.service')


def predecessor_complete():
    receipt = json.loads((PRIORITY / 'result.json').read_text())
    assert receipt['state'] == 'COORDINATORS_DEFERRED' and receipt['untouched_active_run'] == str(PREDECESSOR)
    for unit in DEFERRED_UNITS:
        assert common.prior.base.command('systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value').strip() == '0', unit
    return common.prior.base.completed(PREDECESSOR)


def build(root):
    common.build(root, predecessor_check=predecessor_complete, source_directory='mixgraph-source',
        native_test='test_mixgraph_native', additional_tests=('test_mixgraph_model',),
        documentation='MIXGRAPH.md', manifest='mixgraph-build.sha256',
        profile_driver_test='test_mixgraph_driver', calibrations=[('mixgraph-750k', ['--calibrate', '750000'])])
