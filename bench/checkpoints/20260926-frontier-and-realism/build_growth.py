#!/usr/bin/env python3
"""Shared benchmark-only extension after the completed two-hour reference."""
import json
import pathlib
import build_variable as common

PREDECESSOR = pathlib.Path('/home/ubuntu/axiom-mixgraph-aging.20260927.zhmxri2x')


def predecessor_complete():
    assert json.loads((PREDECESSOR / 'status.json').read_text())['state'] == 'MIXGRAPH_2H_COMPLETE'
    common.prior.base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=PREDECESSOR)
    reports = json.loads((PREDECESSOR / 'comparison.json').read_text())
    assert len(reports) == 3 and len({r['complete']['offered_stream_hash'] for r in reports}) == 1
    for r in reports:
        common.prior.base.completed(pathlib.Path(r['root']))
        assert all(p['generator_qualified'] for p in r['phases'])
    return reports


def build(root):
    common.build(root, predecessor_check=predecessor_complete, source_directory='growth-source',
        native_test='test_growth_native', additional_tests=('test_growth_model', 'test_mixgraph_model'),
        documentation='GROWTH-VARIABLE-KV.md', manifest='growth-build.sha256',
        profile_driver_test='test_growth_driver', profile_output_test='test_growth_output.py',
        extra_driver_tests=(('test_mixgraph_driver', 'test_mixgraph_output.py'),),
        calibrations=[('growth-750k', ['--calibrate','750000'])])
