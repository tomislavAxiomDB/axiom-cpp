import pathlib
import subprocess
import unittest
import locality_campaign as campaign


class Gates(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        campaign.configure()

    def test_schedule_and_locality(self):
        self.assertEqual(campaign.SCHEDULE, 'C:300000,C:300000,C:300000')
        self.assertEqual(campaign.LOCALITY['phase.locality.theta'], '0.8')
        self.assertEqual(campaign.LOCALITY['phase.locality.directions'], 'forward,reverse,forward')
        self.assertEqual(campaign.LOCALITY['phase.insert_budget'], '0')
        self.assertEqual(campaign.base.ORDER, ['axiom-on', 'axiom-off', 'rocks', 'splinter'])

    def test_all_runners_use_same_locality_and_guards(self):
        inputs = campaign.transition_inputs
        for text in (inputs.axiom_runner(), inputs.rocks_runner(pathlib.Path('/home/ubuntu/not-launched')),
                     inputs.splinter_runner()):
            subprocess.run(['bash', '-n'], input=text, text=True, check=True)
            for key, value in campaign.LOCALITY.items():
                self.assertIn('-p '+key+'='+value, text)
            self.assertIn('--schedule '+campaign.SCHEDULE, text)
            self.assertIn('phase.seed='+str(campaign.SEED), text)
            self.assertIn('loadthreadcount=16', text)
            self.assertIn('flock -n 9', text)

    def test_idempotent_splinter_restore_is_retained(self):
        self.assertIn('== "root:disk 660" ]]; then return; fi', campaign.splinter_runner())


if __name__ == '__main__':
    unittest.main()
