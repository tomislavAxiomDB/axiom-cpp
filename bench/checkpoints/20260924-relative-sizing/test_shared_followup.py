import pathlib
import unittest

import shared_followup as shared


class Identity(unittest.TestCase):
    def test_exact_qualified_mode_and_predecessor(self):
        path = pathlib.Path('/qualified-on')
        good = dict(root=str(path), candidate='relative-sizing', revision='full-feeder-v3',
            records=10_000_000, operations=20_000_000, qualification_only=True,
            sharing=True, predecessor=str(shared.OFF), binary_sha256=shared.SHA)
        shared.qualification_identity(path, good)
        for key, value in [('root', '/wrong'), ('candidate', 'wrong'), ('revision', 'v2'),
            ('records', 5_000_000_000), ('operations', 1_000_000_000),
            ('qualification_only', False), ('sharing', False), ('sharing', 'true'),
            ('predecessor', '/wrong'), ('binary_sha256', '0'*64)]:
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                shared.qualification_identity(path, dict(good, **{key:value}))


if __name__ == '__main__':
    unittest.main()
