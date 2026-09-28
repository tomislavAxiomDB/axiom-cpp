#!/usr/bin/env python3
import unittest
from analyze_growth_resources import COUNTERS, Counters, counts, metrics, rejection_episodes


class ResourceTests(unittest.TestCase):
    def row(self, time, value):
        return dict(unix_us=time, **dict.fromkeys(COUNTERS, value))

    def test_interpolation_and_boundaries(self):
        c = Counters([self.row(1000000, 100), self.row(2000000, 300), self.row(3000000, 600)])
        self.assertEqual(c.at(1500000)['dev_reads'], 200)
        self.assertEqual(c.at(3000000)['dev_reads'], 600)
        self.assertEqual(c.delta(1500000, 2500000)['dev_reads'], 250)
        with self.assertRaises(ValueError): c.at(999999)
        with self.assertRaises(ValueError): c.delta(2000000, 1000000)

    def test_resets_and_duplicate_timestamps_refused(self):
        with self.assertRaises(ValueError): Counters([self.row(1, 10), self.row(2, 9)])
        with self.assertRaises(ValueError): Counters([self.row(1, 10), self.row(1, 20)])

    def test_units_and_guest_exclusion(self):
        d = dict.fromkeys(COUNTERS, 0)
        d.update(proc_user_ticks=100, proc_system_ticks=50, cpu_user_ticks=100,
                 cpu_idle_ticks=75, cpu_iowait_ticks=25, dev_read_sectors=4096,
                 dev_write_sectors=2048, dev_reads=100, dev_writes=10)
        m = metrics(d, 2, 100)
        self.assertEqual(m['process_user_cores'], .5)
        self.assertEqual(m['read_MiB_s'], 1)
        self.assertEqual(m['write_MiB_s'], .5)
        self.assertEqual(m['host_iowait_percent'], 12.5)
        self.assertEqual(m['read_iops'], 50)

    def test_counts_include_prior_phase_completions(self):
        op = dict(offered=10, accepted=8, rejected=2, completed=7)
        e = dict(slots=[dict(ops={'READ': op}), dict(ops={'SCAN': op})])
        self.assertEqual(counts(e)['completed'], 14)

    def test_episode_consecutive_definition(self):
        rows = [dict(rejected=x) for x in (0, 3, 4, 0, 1, 0, 5)]
        self.assertEqual([len(e) for e in rejection_episodes(rows)], [2, 1, 1])


if __name__ == '__main__':
    unittest.main()
