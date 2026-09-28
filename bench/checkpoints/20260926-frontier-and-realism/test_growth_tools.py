#!/usr/bin/env python3
import pathlib
import subprocess
import tempfile
import unittest
import growth_inputs as inputs
import build_growth as build


class GrowthTools(unittest.TestCase):
    def test_schedule_settings_and_safety(self):
        with tempfile.TemporaryDirectory() as temp:
            root=pathlib.Path(temp);inputs.configure(root)
            for engine,script in [('axiom',inputs.c.inputs.axiom_runner()),
                ('rocks',inputs.c.inputs.rocks_runner(root)),('splinter',inputs.c.inputs.splinter_runner())]:
                self.assertIn('-p phase.schedule='+inputs.SCHEDULE,script)
                self.assertIn('--schedule '+inputs.SCHEDULE,script)
                self.assertIn('-p offered.workload_model=mixgraph-growth-variable',script)
                self.assertIn('-p offered.value_lengths=long-tail-mean120',script)
                self.assertIn('--workload-model mixgraph-growth-variable',script)
                self.assertIn('check_phase_predecessor.py' if engine=='rocks' else 'sha256sum -c predecessor.sha256',script)
                subprocess.run(['bash','-n'],input=script,text=True,check=True)
                self.assertIn('permission_restore',script)
                self.assertNotIn('-p fieldlength=43',script)
                if engine=='splinter':
                    self.assertIn('capacity=2199023255552',script)
                    self.assertIn('splinterdb.disk_gb=2048',script)
                    self.assertIn('--splinter-disk-bytes 2199023255552',script)
                    self.assertIn('splinterdb.cache_mb=6144',script)
                    build_result = {'binaries': {'libsplinterdb.so': 'qualified-library'}}
                    env = inputs.c.base.splinter_launch_environment(
                        build_result, script, inputs.SPLINTER_DISK_BYTES)
                    self.assertEqual(env['discard_bytes'], '2199023255552')
                    for invalid in (1211180777472, 2199023255553, 0, -1, True, '2199023255552'):
                        with self.assertRaises(AssertionError):
                            inputs.c.base.splinter_launch_environment(build_result, script, invalid)
                self.assertIn('flock',script)
        self.assertEqual(inputs.RATES,[100000,200000,350000,500000,350000,200000])
        self.assertEqual(inputs.SCHEDULE,','.join(['M1:1200000']*6))
        self.assertEqual(build.PREDECESSOR.name,'axiom-mixgraph-aging.20260927.zhmxri2x')


if __name__=='__main__':unittest.main()
