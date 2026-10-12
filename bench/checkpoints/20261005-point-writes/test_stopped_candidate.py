#!/usr/bin/env python3
"""Stop evidence cannot authorize a different PID, run or later launch."""
import copy
import json
import unittest
import check_stopped_candidate as gate


class StopReceiptTest(unittest.TestCase):
    def setUp(self):
        self.status = gate.fields((gate.STOPPED/'tracked-service.status').read_text())
        self.request = json.loads(gate.REQUEST.read_text())
        self.coordinator = json.loads((gate.CAMPAIGN/'status.json').read_text())

    def check(self, status=None, request=None, coordinator=None):
        gate.check_receipts(self.status if status is None else status,
                            self.request if request is None else request,
                            self.coordinator if coordinator is None else coordinator)

    def test_exact_stopped_receipt(self):
        self.check()

    def test_replacement_identities_are_rejected(self):
        for field in ('unit', 'service_pid', 'service_start_ticks', 'ycsb_pid',
                      'ycsb_start_ticks', 'wrapper_pid', 'result_dir'):
            with self.subTest(field=field):
                changed = copy.deepcopy(self.status)
                changed[field] += '-replacement'
                with self.assertRaises(AssertionError): self.check(status=changed)

    def test_request_cannot_target_another_run(self):
        for field in ('request_utc', 'status_file', 'expected_unit',
                      'expected_main_pid', 'expected_native_pid'):
            with self.subTest(field=field):
                changed = copy.deepcopy(self.request)
                changed[field] = str(changed[field]) + '-replacement'
                with self.assertRaises(AssertionError): self.check(request=changed)

    def test_launch_after_request_is_rejected(self):
        changed = copy.deepcopy(self.status)
        changed['started_utc'] = '2026-10-05T21:03:00Z'
        request = copy.deepcopy(self.request)
        request['status_at_request'] = request['status_at_request'].replace(
            self.status['started_utc'], changed['started_utc'])
        with self.assertRaises(AssertionError): self.check(status=changed, request=request)

    def test_incomplete_stop_is_rejected(self):
        for field, value in (('state', 'RUNNING'), ('exit', '0'),
                             ('permission_restore', 'FAIL'),
                             ('permission_restore_utc', '2026-10-05T21:02:00Z')):
            with self.subTest(field=field):
                changed = copy.deepcopy(self.status)
                changed[field] = value
                with self.assertRaises(AssertionError): self.check(status=changed)

    def test_automatic_retry_is_rejected(self):
        changed = copy.deepcopy(self.coordinator)
        changed['automatic_retry'] = True
        with self.assertRaises(AssertionError): self.check(coordinator=changed)


if __name__ == '__main__':
    unittest.main()
