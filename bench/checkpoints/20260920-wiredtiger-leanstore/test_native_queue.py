import unittest

from queue_native_pilot import predecessor_idle


class SlotWait(unittest.TestCase):
    def test_exit_not_unrelated_success(self):
        expected = dict(unit='exact.service', pid=123, start_ticks='456')
        for result in ('COMPLETE_BUILD_AND_BINDING_GATES_ONLY', 'FAILED'):
            status = dict(expected, state=result)
            for state in ('inactive', 'failed'):
                self.assertTrue(predecessor_idle(expected, status, dict(ActiveState=state, MainPID='0'), False))
            self.assertFalse(predecessor_idle(expected, status, dict(ActiveState='active', MainPID='123'), True))
            self.assertFalse(predecessor_idle(expected, status, dict(ActiveState='deactivating', MainPID='0'), False))
            self.assertFalse(predecessor_idle(expected, status, dict(ActiveState='inactive', MainPID='0'), True))

    def test_replaced_identity_rejected(self):
        expected = dict(unit='exact.service', pid=123, start_ticks='456')
        for key, value in (('unit', 'other.service'), ('pid', 9), ('start_ticks', '0')):
            with self.assertRaises(RuntimeError):
                predecessor_idle(expected, dict(expected, **{key: value}),
                                 dict(ActiveState='inactive', MainPID='0'), False)


if __name__ == '__main__':
    unittest.main()
