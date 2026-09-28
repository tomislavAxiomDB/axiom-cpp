#!/usr/bin/env python3
"""Offline configuration and idempotent-restoration gates; no engine writes."""
import pathlib
import subprocess
import tempfile
import unittest
import burst_campaign as burst


class Gates(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        burst.configure()

    def test_schedule(self):
        schedule = burst.SCHEDULE.split(',')
        self.assertEqual(len(schedule), 8)
        self.assertEqual(sum(int(s.split(':')[1]) for s in schedule), 1290000)
        self.assertEqual([s for s in schedule if s.startswith('A:')], ['A:30000'] * 3)

    def test_templates(self):
        templates = [burst.transition_inputs.axiom_runner(), burst.fixed_splinter_runner(),
                     burst.transition_inputs.rocks_runner(pathlib.Path('/home/ubuntu/not-launched'))]
        for text in templates:
            subprocess.run(['bash', '-n'], input=text, text=True, check=True)
            self.assertIn('phase.schedule=' + burst.SCHEDULE, text)
            self.assertIn('--schedule ' + burst.SCHEDULE, text)
            self.assertIn('phase.seed=' + str(burst.SEED), text)
            self.assertIn('loadthreadcount=16', text)
            self.assertIn('flock -n 9', text)

    def test_second_restore_does_not_append(self):
        text = burst.fixed_splinter_runner()
        begin = text.index('restore() {\n')
        function = text[begin:text.index('\n}\n', begin) + 3]
        with tempfile.TemporaryDirectory(prefix='burst-restore-test.') as directory:
            status = pathlib.Path(directory) / 'status'
            script = '''set -Eeuo pipefail
status=$1
raw=mock-device-never-opened
calls=0
identity() { :; }
idle() { :; }
fail() { exit 9; }
now() { printf '2026-09-25T00:00:00Z'; }
stat() { printf 'root:disk 660'; }
sudo() { calls=$((calls+1)); }
field() { awk -F= -v key="$2" '$1==key {v=substr($0,length(key)+2)} END {print v}' "$1"; }
: > "$status"
''' + function + '''
restore
before=$(sha256sum "$status")
restore
[[ $(sha256sum "$status") == "$before" && $calls == 2 ]]
'''
            subprocess.run(['bash', '-c', script, 'test', str(status)], check=True)
            self.assertEqual(status.read_text().count('permission_restore=PASS'), 1)


if __name__ == '__main__':
    unittest.main()
