#!/usr/bin/env python3
"""Exercise refusal paths without permitting any destructive subprocess."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'workloads'))
import snapshot_raw_lifecycle as raw


class RawLifecycleTests(unittest.TestCase):
    def test_wrong_serial_fails_before_mutation(self):
        with tempfile.TemporaryDirectory(dir='/mnt/nvme1') as directory:
            with patch.object(raw, 'output', return_value='different-device'), patch.object(raw.subprocess, 'run') as run:
                with self.assertRaisesRegex(RuntimeError, 'device serial'):
                    raw.prepare(Path(directory))
                run.assert_not_called()
                self.assertEqual(list(Path(directory).iterdir()), [])

    def test_mounted_device_fails_before_mutation(self):
        with tempfile.TemporaryDirectory(dir='/mnt/nvme1') as directory:
            with patch.object(raw, 'output', side_effect=[raw.SERIAL, '3750000000000', 'nvme2n1']), \
                 patch.object(raw.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0)) as run:
                with self.assertRaisesRegex(RuntimeError, 'device mounted'):
                    raw.prepare(Path(directory))
                self.assertEqual(run.call_count, 1)
                self.assertEqual(run.call_args.args[0][0], 'findmnt')
                self.assertEqual(list(Path(directory).iterdir()), [])

    def test_changed_predecessor_fails_before_mutation(self):
        prior = raw.fields(raw.PREDECESSOR / 'tracked-service.status')
        for key, wrong in [('service_pid', '1'), ('ycsb_start_ticks', '1'), ('state', 'RUNNING'),
                           ('exit', '1'), ('validation', 'FAILED'), ('permission_restore', 'FAILED')]:
            with self.subTest(key=key), tempfile.TemporaryDirectory(dir='/mnt/nvme1') as directory:
                with patch.object(raw, 'identity_idle'), patch.object(raw, 'output', return_value='root:disk 660'), \
                     patch.object(raw, 'fields', return_value={**prior, key: wrong}), patch.object(raw.subprocess, 'run') as run:
                    with self.assertRaisesRegex(RuntimeError, 'predecessor identity/completion'):
                        raw.prepare(Path(directory))
                    run.assert_not_called()
                    self.assertEqual(list(Path(directory).iterdir()), [])

    def test_existing_attempt_cannot_be_reused(self):
        with tempfile.TemporaryDirectory(dir='/mnt/nvme1') as directory:
            path = Path(directory) / 'raw-lifecycle.json'
            path.write_text('{}')
            with patch.object(raw, 'check') as check:
                with self.assertRaisesRegex(RuntimeError, 'already attempted'):
                    raw.prepare(Path(directory))
                check.assert_not_called()


if __name__ == '__main__':
    unittest.main()
