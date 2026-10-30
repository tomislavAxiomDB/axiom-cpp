"""Reject drift in InnoDB's explicit budgets and durability contract."""
import copy
import unittest
from innodb_profile import verify


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.profile = {'profile':'innodb-kv-resource-mapping-v1', 'expected_variables':{
            'innodb_buffer_pool_size':'1073741824', 'innodb_log_file_size':'1073741824',
            'innodb_flush_log_at_trx_commit':'1', 'innodb_doublewrite':'ON',
            'innodb_checksum_algorithm':'full_crc32', 'innodb_read_io_threads':'4',
            'innodb_io_capacity':'21083', 'tx_isolation':'REPEATABLE-READ'}}
        self.settings = {'variables':copy.deepcopy(self.profile['expected_variables'])}

    def test_exact_profile(self):
        verify(self.profile, self.settings)

    def test_resource_and_guarantee_drift(self):
        for key in self.profile['expected_variables']:
            with self.subTest(key=key):
                changed=copy.deepcopy(self.settings)
                changed['variables'][key]='unapproved'
                with self.assertRaises(AssertionError):
                    verify(self.profile,changed)

    def test_missing_setting_and_unknown_profile(self):
        with self.assertRaises(AssertionError):
            verify(self.profile,{'variables':{}})
        self.profile['profile']='unknown'
        with self.assertRaises(AssertionError):
            verify(self.profile,self.settings)


if __name__ == '__main__':
    unittest.main()
