#!/usr/bin/env python3
"""Focused parser and counter-accounting tests; no database or device access."""
import tempfile
import unittest
from pathlib import Path

import analyze_route_admission_run as analyze


class RouteAdmissionAnalysisTests(unittest.TestCase):
    def test_interleaved_progress_and_separate_workload(self):
        log = ('prefix Load threads: 16\n'
               'noise2026-09-14 00:00:00 0 sec: 0 operations;\n'
               '[partial diagnostic]2026-09-14 00:00:10 10 sec: 100 operations;'
               '2026-09-14 00:00:10 10 sec: 105 operations;\n'
               'Load runtime(sec): 10.75\nLoad operations(ops): 110\n'
               'Run threads: 96\n'
               '2026-09-14 00:00:21 10 sec: 80 operations; [READ: Count=40]\n'
               '2026-09-14 00:00:31 20 sec: 150 operations;\n')
        progress = analyze.parse_progress(log)
        self.assertEqual(progress['phase'], 'workload')
        self.assertEqual(progress['load']['points'][-1]['operations'], 105)
        self.assertEqual(progress['workload']['points'][-1]['operations'], 150)
        self.assertEqual(analyze.interpolate(progress['load'], 110), 10.75)
        self.assertEqual(analyze.interpolate(progress['load'], 52.5), 5)
        self.assertIsNone(analyze.interpolate(progress['load'], 111))
        report = analyze.progress_report(progress, progress, {}, 0)
        self.assertEqual(report['recent_ops_s'], 7)
        self.assertEqual(report['baseline_same_operations_seconds'], 20)

    def test_complete_summary_without_last_heartbeat(self):
        log = ('Load threads: 16\n2026-09-14 00:00:10 10 sec: 100 operations;\n'
               'Load runtime(sec): 12.5\nLoad operations(ops): 150\n')
        progress = analyze.parse_progress(log)
        result = analyze.progress_report(progress, progress, {}, 0)
        self.assertEqual(result['operations'], 150)
        self.assertEqual(result['elapsed_seconds'], 12.5)
        self.assertEqual(result['elapsed_speedup_vs_baseline'], 1)

    def test_overlap_is_disjoint_but_unions_are_preserved(self):
        ns = analyze.NS
        phases = [(0, 4 * ns, 'producer'), (0, 4 * ns, 'producer'),
                  (2 * ns, 6 * ns, 'drain')]
        samples = [(0, 6 * ns, {'read_GiB_s': 2, 'write_GiB_s': 1, 'process_cores': 3})]
        result = analyze.integrate(samples, phases, 0, 6 * ns)
        self.assertEqual(result['producer']['sample_seconds'], 4)
        self.assertEqual(result['drain']['sample_seconds'], 2)
        self.assertEqual(result['whole']['sample_seconds'], 6)
        self.assertEqual(result['whole']['read_GiB'], 12)
        self.assertEqual(result['whole']['process_cores'], 3)
        self.assertEqual(result['whole']['ge3_GiB_s_seconds'], 6)
        wall = analyze.phase_wall(phases, 0, 6 * ns)
        self.assertEqual(wall['phase_union_seconds']['producer'], 4)
        self.assertEqual(wall['phase_union_seconds']['drain'], 4)
        self.assertEqual(wall['different_phase_overlap_seconds'], 2)
        clipped = analyze.integrate(samples, phases, ns, 3 * ns)
        self.assertEqual(clipped['whole']['sample_seconds'], 2)

    def test_cpu_guest_is_not_counted_twice_and_pid_reuse_is_rejected(self):
        first = {name: '0' for name in
                 ['proc_user_ticks', 'proc_system_ticks', 'dev_read_sectors', 'dev_write_sectors'] +
                 ['cpu_' + kind + '_ticks' for kind in analyze.CPU_FIELDS]}
        first.update(pid='1', start_ticks='42', uptime_seconds='1', unix_us='1000000')
        second = dict(first, uptime_seconds='2', unix_us='2000000',
                      proc_user_ticks='100', proc_system_ticks='50',
                      cpu_user_ticks='100', cpu_system_ticks='100', cpu_idle_ticks='50',
                      cpu_iowait_ticks='25', cpu_steal_ticks='25', cpu_guest_ticks='90',
                      dev_read_sectors='2097152')
        _, _, metrics = analyze.cpu_interval(first, second, 100)
        self.assertEqual(metrics['process_cores'], 1.5)
        self.assertEqual(metrics['system_busy_cores'], 2)
        self.assertEqual(metrics['system_idle_cores'], .5)
        self.assertEqual(metrics['system_iowait_cores'], .25)
        self.assertEqual(metrics['read_GiB_s'], 1)
        second['start_ticks'] = '43'
        self.assertIsNone(analyze.cpu_interval(first, second, 100))

    def test_iostat_first_sample_and_duplicate_timestamps(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'iostat.log'
            path.write_text('2026-09-14T00:00:01+0000\nDevice rMB/s wMB/s %util aqu-sz\n'
                            'nvme2n1 1024 2048 50 2\n'
                            '2026-09-14T00:00:01+0000\nnvme2n1 0 0 0 0\n'
                            '2026-09-14T00:00:02+0000\nnvme2n1 2048 0 20 1\n')
            samples, meta = analyze.read_iostat(path, 'nvme2n1')
        self.assertEqual(len(samples), 2)
        self.assertEqual(samples[0][1] - samples[0][0], analyze.NS)
        self.assertEqual(samples[0][2]['read_GiB_s'], 1)
        self.assertEqual(meta['non_one_second_intervals'], 1)


if __name__ == '__main__':
    unittest.main()
