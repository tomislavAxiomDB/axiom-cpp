import pathlib
import tempfile
import unittest
import geometry

class Tests(unittest.TestCase):
    def test_stable_output_is_not_route_work(self):
        text='''AXIOM_CONFIG lsm_k_general=8 lsm_k_l0=2 l0_max_generations=2
[axiom-flush-ranges] subject=bucket-4 workers=1 records=100 dummy=1
[axiom-flush-ranges] subject=bucket-12 workers=1 records=200 dummy=1
[tiering] destination-fold route conservation out=bucket-19 resident=12 source=350 removed=300 resident-remaining=250 stable-value=1 destination-level-preserved=1
[tiering] route-flip sweep: bucket-19 keys=350 remove-values=[ 4 12 ]
[tiering] free-inputs bucket-4 bucket-12 (out=bucket-19)
Run threads: 96
[axiom-routing-level] level=0 entries=0 bsp=20 lookahead=12 contract_k=32 packed_bpe=16 value_width_min=12 value_width_max=12
[axiom-routing-level] level=1 entries=0 bsp=20 lookahead=12 contract_k=32 packed_bpe=16 value_width_min=12 value_width_max=12
[axiom-routing-level] level=2 entries=0 bsp=20 lookahead=12 contract_k=32 packed_bpe=16 value_width_min=12 value_width_max=12
[axiom-routing-level] level=3 entries=250 bsp=20 lookahead=12 contract_k=32 packed_bpe=16 value_width_min=12 value_width_max=12
'''
        with tempfile.TemporaryDirectory() as name:
            root=pathlib.Path(name); (root/'run.log').write_text(text)
            result=geometry.analyze(root)
            self.assertEqual(result['latest'][2]['runs'][0]['records'],250)
            self.assertTrue(all(t['matches_routing'] for t in result['final_non_l0']))
            self.assertEqual(result['missing_logged_inputs'],[])

if __name__=='__main__': unittest.main()
