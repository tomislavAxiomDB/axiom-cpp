#!/usr/bin/env python3
"""Reject stale stop identities without touching any process or benchmark."""
import copy
import unittest
import check_stopped_candidate as gate


class StopReceiptTests(unittest.TestCase):
    def setUp(self):
        self.status = gate.fields(gate.STOPPED/'tracked-service.status')
        self.request = gate.fields(gate.STOPPED/'stop-request.env')
        self.coordinator = dict(state='HALTED', automatic_retry=False)

    def test_exact_stopped_candidate(self):
        gate.check_receipts(self.status, self.request, self.coordinator)

    def test_reject_replacement_or_identity_mismatch(self):
        for key in gate.IDENTITY:
            with self.subTest(key=key), self.assertRaises(AssertionError):
                changed = copy.copy(self.status); changed[key] = 'different'
                gate.check_receipts(changed, self.request, self.coordinator)

    def test_request_cannot_stop_newer_launch(self):
        self.status['started_utc'] = '2026-09-28T05:20:00Z'
        with self.assertRaises(AssertionError):
            gate.check_receipts(self.status, self.request, self.coordinator)

    def test_no_invented_completed_status(self):
        self.status.update(state='EXITED', exit='0')
        with self.assertRaises(AssertionError):
            gate.check_receipts(self.status, self.request, self.coordinator)

    def test_unrestored_permissions_block(self):
        self.status['permission_restore'] = 'FAIL'
        with self.assertRaises(AssertionError):
            gate.check_receipts(self.status, self.request, self.coordinator)

    def test_retrying_coordinator_blocks(self):
        self.coordinator['automatic_retry'] = True
        with self.assertRaises(AssertionError):
            gate.check_receipts(self.status, self.request, self.coordinator)

    def test_changed_stop_request_blocks(self):
        self.request['stop_request_utc'] = '2026-09-28T05:21:00Z'
        with self.assertRaises(AssertionError):
            gate.check_receipts(self.status, self.request, self.coordinator)


if __name__ == '__main__':
    unittest.main()
