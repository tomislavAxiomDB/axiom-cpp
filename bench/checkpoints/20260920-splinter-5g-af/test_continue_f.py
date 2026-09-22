import json
import unittest
import continue_f_after_failed_e as gate
import finalize_f_continuation as finalizer


class ContinuationGate(unittest.TestCase):
    def setUp(self):
        self.status = dict(line.split('=', 1) for line in
                           (gate.E / 'tracked-service.status').read_text().splitlines()
                           if '=' in line)
        self.request = json.loads((gate.E / gate.REQUEST_FILE).read_text())
        self.campaign = json.loads((gate.CAMPAIGN / 'campaign-status.json').read_text())
        self.partial = json.loads((gate.E / 'partial-failure.json').read_text())

    def check(self, status=None, request=None, campaign=None, partial=None):
        gate.check_fields(self.status if status is None else status,
                          self.request if request is None else request,
                          self.campaign if campaign is None else campaign,
                          self.partial if partial is None else partial)

    def test_exact_authorized_e(self):
        self.check()

    def test_reject_wrong_or_successful_predecessor(self):
        for key, value in [('state', 'RUNNING'), ('exit', '0'), ('validation', 'PASS'),
                           ('service_pid', '1'), ('ycsb_pid', '1'),
                           ('service_start_ticks', '1'), ('ycsb_start_ticks', '1'),
                           ('wrapper_pid', '1'), ('permission_restore', 'FAIL'),
                           ('started_utc', '2026-09-21T04:00:00Z')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.check(status=dict(self.status, **{key: value}))

    def test_reject_unbound_request(self):
        for key, value in [('request_received_utc', '2026-09-20T03:50:49Z'),
                           ('expected_main_pid', 1), ('expected_ycsb_start_ticks', 1),
                           ('controller_pid', 1), ('status_file', '/tmp/unrelated')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.check(request=dict(self.request, **{key: value}))

    def test_original_failure_cannot_be_rewritten(self):
        for key, value in [('state', 'COMPLETE'), ('active_arm', 'F'),
                           ('controller_pid', 1), ('completed', {})]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.check(campaign=dict(self.campaign, **{key: value}))
        for key, value in [('result', 'PASS'), ('final_workload_throughput_txn_s', 61951),
                           ('completed_transactions', 200000000)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.check(partial=dict(self.partial, **{key: value}))


class FIdentityGate(unittest.TestCase):
    def test_exact_f_and_reject_replacements(self):
        row = dict(finalizer.F_IDENTITY, unit=finalizer.F_UNIT,
                   result_dir=str(finalizer.F), workload_letter='F', records='5000000000',
                   operations='1000000000', threads='96', cache_bytes='5368709120')
        finalizer.check_f_identity(row)
        for key, value in [('service_pid', '1'), ('ycsb_start_ticks', '1'),
                           ('workload_letter', 'E'), ('operations', '200000000'),
                           ('cache_bytes', '6442450944'), ('threads', '40')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                finalizer.check_f_identity(dict(row, **{key: value}))


if __name__ == '__main__':
    unittest.main()
