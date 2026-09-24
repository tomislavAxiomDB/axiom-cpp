#!/usr/bin/env python3
import json
import pathlib
import tempfile
import unittest
from unittest import mock

import finish_competitor_mixed as report


class ReportTests(unittest.TestCase):
    def test_report_binds_qualified_library_and_rejects_unknown(self):
        with tempfile.TemporaryDirectory() as directory:
            parent = pathlib.Path(directory)
            root = parent / 'runs/mixed'
            root.mkdir(parents=True)
            (root / 'tracked-service.status').write_text('unit=fixture.service\n')
            config = dict(root=str(parent), binary_sha256=report.splinter.BINARY_SHA,
                library_sha256=report.rocks.QUALIFIED_SPLINTER_LIBRARIES[1])
            (parent / 'campaign.json').write_text(json.dumps(config))
            with mock.patch.object(report.splinter, 'verify_completed', return_value=({}, {'fixture': True})) as verify:
                self.assertEqual(report.verified_summary('splinter', root), {'fixture': True})
                verify.assert_called_once_with(root, 'fixture.service', 5000000000, 1000000000,
                    expected_library_sha=config['library_sha256'])
            config['library_sha256'] = 'unknown'
            (parent / 'campaign.json').write_text(json.dumps(config))
            with self.assertRaisesRegex(RuntimeError, 'unqualified Splinter'):
                report.verified_summary('splinter', root)

    def test_native_qualification_boundaries_but_no_5b_claim(self):
        root = pathlib.Path('/home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k/runs/qualify-mixed')
        summary = json.loads((root / 'summary.json').read_text())
        starts = report.phase_starts(root / 'run.log')
        intervals = {name: (starts[name], summary['metrics'][name.title() + ' runtime(sec)'])
                     for name in ('load', 'run')}
        resources = report.resource_intervals(root / 'cpu-io-samples.tsv', intervals)
        for result in resources.values():
            self.assertGreater(result['coverage_fraction'], 0)
            self.assertLessEqual(result['coverage_fraction'], 1)
            self.assertGreater(result['cpu_total_seconds'], 0)
        # This 2.42-second qualification load exposes the sampler startup gap:
        # preserve its actual coverage, never extrapolate it to a full phase.
        self.assertAlmostEqual(resources['load']['coverage_fraction'], .6299862715747164)
        with self.assertRaisesRegex(RuntimeError, 'not a full 5B'):
            report.analyze(root, summary)

    def test_enclosed_counters_use_declared_clock_and_reject_regression(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / 'samples.tsv'
            header = '# clk_tck=1000\nunix_us\tproc_user_ticks\tproc_system_ticks\tdev_read_sectors\tdev_write_sectors\tdev_reads\tdev_writes\n'
            rows = '900000\t0\t0\t0\t0\t0\t0\n1000000\t1000\t0\t2048\t2048\t10\t10\n2000000\t3000\t1000\t4096\t6144\t20\t30\n2100000\t9999\t9999\t9999\t9999\t99\t99\n'
            path.write_text(header + rows)
            values = report.resource_intervals(path, {'run': (1.0, 1.0)})['run']
            self.assertEqual(values['cpu_total_seconds'], 3)
            self.assertEqual(values['coverage_fraction'], 1)
            self.assertEqual(values['read_GiB'], 1 / 1024)
            self.assertEqual(values['writes'], 20)
            path.write_text(header + rows.replace('2000000\t3000', '2000000\t500'))
            with self.assertRaisesRegex(RuntimeError, 'invalid resource counter'):
                report.resource_intervals(path, {'run': (1.0, 1.0)})

    def test_create_only_derived_artifacts(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / 'result'
            report.immutable(path, b'original')
            report.immutable(path, b'original')
            with self.assertRaisesRegex(RuntimeError, 'derived artifact changed'):
                report.immutable(path, b'changed')
            self.assertEqual(path.read_bytes(), b'original')


if __name__ == '__main__':
    unittest.main()
