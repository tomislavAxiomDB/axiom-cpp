#!/usr/bin/env python3
import subprocess
import unittest

from bcd_campaign import A, ARMS, SHA, runner_text


class CampaignTests(unittest.TestCase):
    def test_requested_arms_and_unchanged_settings(self):
        self.assertEqual(ARMS, {'B': 1000000000, 'C': 500000000, 'D': 1000000000})
        self.assertEqual(SHA, 'b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4')
        template = (A / 'runner.sh').read_text()
        text = runner_text(template)
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)
        for value in ('recordcount=5000000000', 'loadthreadcount=16', 'runthreadcount=96',
                      'axiom.page_cache_bytes=65536', 'axiom.page_cache_share_pipeline=true',
                      'axiom.disable_wal=true', 'axiom.trlmap_governor_fpr=0.025',
                      'axiom.memtable_bytes=11960320', 'axiom.memtable_pipeline_budget_bytes=637534208',
                      'fresh-pool-header', 'predecessor-incomplete', 'prior_service_ticks',
                      'prior_ycsb_ticks', 'verify_full_cache.py', 'verify_workspace.py',
                      'verify_fold_policy.py', '-s -load -run'):
            self.assertIn(value, text)
        self.assertEqual(text.replace(
            '[[ $workload == B || $workload == C || $workload == D ]]', '[[ $workload == A ]]').replace(
            'axiom-ycsb-postload-shared-cache-bcd-*.service',
            'axiom-ycsb-postload-shared-cache-1x-*.service'), template)


if __name__ == '__main__':
    unittest.main()
