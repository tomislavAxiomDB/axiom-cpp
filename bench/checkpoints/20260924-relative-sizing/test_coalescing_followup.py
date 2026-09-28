import pathlib
import unittest
import coalescing_followup as queue


class Identity(unittest.TestCase):
    def test_v5_only_exact_on_predecessor(self):
        root = pathlib.Path('/qualified-v5')
        sha = 'a'*64
        good = dict(root=str(root), candidate='relative-sizing', revision='all-tier-growth-v5',
            records=10000000, operations=20000000, sharing=True, qualification_only=True,
            binary_sha256=sha, predecessor=str(queue.PREVIOUS))
        queue.identity(root, good, sha)
        for key, value in [('root','/wrong'),('candidate','wrong'),('revision','full-feeder-v3'),
            ('revision','scan-pressure-v4'),
            ('records',5000000000),('operations',1000000000),('sharing',False),('sharing','true'),
            ('qualification_only',False),('binary_sha256','b'*64),('predecessor','/wrong')]:
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                queue.identity(root, dict(good, **{key:value}), sha)
        for invalid in ('', 'x'*64, 'a'*63):
            with self.assertRaises(RuntimeError):
                queue.identity(root, dict(good, binary_sha256=invalid), invalid)


if __name__ == '__main__':
    unittest.main()
