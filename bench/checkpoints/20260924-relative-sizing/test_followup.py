import pathlib
import tempfile
import unittest
from unittest import mock
import followup


class Guards(unittest.TestCase):
    def test_exact_predecessor(self):
        good=dict(root=str(followup.FIRST),candidate='relative-sizing',
            binary_sha256=followup.FIRST_SHA,sharing=False,records=5_000_000_000,
            operations=1_000_000_000,qualification_only=False)
        followup.verify_first(good)
        for key,value in [('root','/wrong'),('binary_sha256','0'*64),('sharing',True),
            ('records',10_000_000),('qualification_only',True)]:
            with self.subTest(key=key),self.assertRaises(RuntimeError):
                followup.verify_first(dict(good,**{key:value}))

    def test_waits_for_inactive(self):
        with tempfile.TemporaryDirectory() as name:
            path=pathlib.Path(name)/'status'
            path.write_text('unit=candidate\nservice_pid=42\nycsb_pid=53\n')
            with mock.patch.object(followup.prepare.support,'live',side_effect=[
                    dict(ActiveState='active',MainPID='42'),dict(ActiveState='inactive',MainPID='0')]), \
                 mock.patch.object(followup.time,'sleep') as sleep:
                followup.wait_inactive('candidate',path,{'ycsb_pid':'53'})
                sleep.assert_called_once_with(10)
            with mock.patch.object(followup.prepare.support,'live',return_value=dict(ActiveState='active',MainPID='42')), \
                 mock.patch.object(followup.time,'sleep') as sleep:
                with self.assertRaises(RuntimeError):
                    followup.wait_inactive('candidate',path,{'ycsb_pid':'99'})
                sleep.assert_not_called()


if __name__=='__main__': unittest.main()
