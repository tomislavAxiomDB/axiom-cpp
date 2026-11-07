#!/usr/bin/env python3
"""Collector exit races must retain wait4 receipts, never hide live failures."""
from pathlib import Path
import subprocess
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from run_range_move_compaction_verified import reap_after_sample_denial


class ExitReceipt(unittest.TestCase):
    def child(self, code=0):
        # The handshake guarantees that the collector sees a live child first.
        child = subprocess.Popen([sys.executable, '-c',
            'import sys,time; print("ready",flush=True); sys.stdin.readline(); '
            'time.sleep(.05); sys.exit(int(sys.argv[1]))', str(code)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.assertEqual(child.stdout.readline().strip(), 'ready')
        self.addCleanup(self.cleanup, child)
        fields = Path(f'/proc/{child.pid}/stat').read_text().rsplit(') ', 1)[1].split()
        self.assertNotIn(fields[0], ('Z', 'X', 'x'))
        return child, int(fields[19])

    @staticmethod
    def cleanup(child):
        if child.poll() is None:
            child.terminate()
            child.wait(timeout=5)
        child.stdin.close()
        child.stdout.close()

    def test_pre_zombie_exit_preserves_status_and_usage(self):
        for code in (0, 7):
            with self.subTest(code=code):
                child, start = self.child(code)
                child.stdin.write('exit\n'); child.stdin.flush()
                usage = reap_after_sample_denial(child, start)
                self.assertIsNotNone(usage)
                self.assertEqual(child.returncode, code)
                self.assertGreater(usage.ru_maxrss, 0)

    def test_live_child_is_not_excused(self):
        child, start = self.child()
        self.assertIsNone(reap_after_sample_denial(child, start, .02))
        self.assertIsNone(child.poll())

    def test_identity_mismatch_is_rejected_without_reaping(self):
        child, start = self.child()
        with self.assertRaisesRegex(RuntimeError, 'identity changed'):
            reap_after_sample_denial(child, start + 1)
        self.assertIsNone(child.poll())


if __name__ == '__main__':
    unittest.main()
