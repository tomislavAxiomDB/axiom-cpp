#!/usr/bin/env python3
"""Read-only exact-incident proof and mutation rejection; no benchmark calls."""
import unittest
import finalize_initial_transitions as finish


class Proof(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.status = (finish.ARM / 'tracked-service.status').read_bytes()
        cls.manifest = (finish.ARM / 'completed-results.sha256').read_bytes()

    def test_exact_original_prefix(self):
        self.assertEqual(finish.digest(finish.prove_duplicate(self.status, self.manifest)), finish.PREFIX_SHA)

    def test_changed_measurement_hash_rejected(self):
        with self.assertRaisesRegex(ValueError, 'manifest changed'):
            finish.prove_duplicate(self.status, self.manifest.replace(b'005192', b'005193'))

    def test_arbitrary_or_missing_append_rejected(self):
        for changed in (self.status + b'x', self.status[:-1], self.status[:-len(finish.SUFFIX)],
                        self.status + finish.SUFFIX, self.status.replace(b'exit=0', b'exit=1'),
                        self.status.replace(b'validation=PASS', b'validation=FAIL')):
            with self.subTest(changed=changed[-90:]):
                with self.assertRaisesRegex(ValueError, 'status changed'):
                    finish.prove_duplicate(changed, self.manifest)


if __name__ == '__main__':
    unittest.main()
