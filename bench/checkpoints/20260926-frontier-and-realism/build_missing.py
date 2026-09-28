#!/usr/bin/env python3
"""Missing-read driver successor; unchanged qualified native engine objects."""
import json
import pathlib
import build_variable as common

PREDECESSOR = pathlib.Path('/home/ubuntu/axiom-scan-frontier.20260926.wycutoc4')


def predecessor_complete():
    assert json.loads((PREDECESSOR / 'status.json').read_text())['state'] == 'SCAN_CACHE_FRONTIER_COMPLETE'
    common.prior.base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=PREDECESSOR)
    reports = json.loads((PREDECESSOR / 'comparison.json').read_text())
    assert len(reports) == 9
    for report in reports:
        common.prior.base.completed(pathlib.Path(report['root']))
        assert all(p['generator_qualified'] for p in report['phases'])
    return reports


def build(root):
    return common.build(root, predecessor_check=predecessor_complete,
        source_directory='missing-source', native_test='test_missing_native',
        additional_tests=('test_missing_gets',), documentation='MISSING-GETS.md',
        manifest='missing-build.sha256', calibrations=[
            (f'missing-{percent}', ['--calibrate-missing', str(percent), '1200000'])
            for percent in (0, 10, 50, 100)])
