#!/usr/bin/env python3
"""Corrected fold-policy checker: every frozen rejection stays, plus attribution."""
import importlib.util
import json
import pathlib
import unittest

HERE = pathlib.Path(__file__).resolve().parent
FROZEN = HERE.parent / '20260922-v39-pipeline-sweep' / 'verify_fold_policy.py'
FROZEN_SHA256 = '0da7c9bd67d2c0ca6b7304a02b5d9f960550f43a91a599b704d874eb9aab6362'


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


corrected = load(HERE / 'verify_fold_policy.py', 'corrected_fold_policy')
frozen = load(FROZEN, 'frozen_fold_policy')
analyze = corrected.analyze

CONFIG = '[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages\n'
CLAIM = ('[tiering] rolling-oversized-fold-claim source-tier=3 destination-tier=4 '
         'resident=57 incoming-runs=4 resident-pages=100 incoming-pages=400 exact-carry=0 '
         'existing-id-window=2 incoming-intermediate=0\n')
COMMIT = '[tiering] rolling-oversized-fold-commit source-tier=3 out=bucket-56 retired-resident=57 bottom-untouched=0\n'
ALLOC = '[tiering] alloc-out bucket-56\n'
OWN_DONE = '[tiering] free-inputs bucket-57 bucket-48 (out=bucket-56)\n'
OTHER = '[tiering] alloc-out bucket-36\n'
OTHER_DONE = '[tiering] free-inputs bucket-0 bucket-1 bucket-2 (out=bucket-36)\n'

RUNS = {
    'original': '/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k',
    'c2-first': '/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0',
    'c2-repeat': '/home/ubuntu/axiom-c2-repeat.20260929.3t5nfqc0/growth.growth-3t5nfqc0/runs/axiom-on-growth-3t5nfqc0',
    'h7pi3mmj': '/home/ubuntu/axiom-release-run.20260930.h7pi3mmj/growth.growth-h7pi3mmj/runs/axiom-on-growth-h7pi3mmj',
    'pkljpskx': '/home/ubuntu/axiom-l0fix-run.20261001.pkljpskx/growth.growth-pkljpskx/runs/axiom-on-growth-pkljpskx',
}


class FrozenBehaviourKept(unittest.TestCase):
    """The frozen tests from 20260922-v39-pipeline-sweep/test_tools.py, unchanged."""

    def test_frozen_source_untouched(self):
        import hashlib
        self.assertEqual(hashlib.sha256(FROZEN.read_bytes()).hexdigest(), FROZEN_SHA256)

    def test_no_eligible_fold_is_valid(self):
        self.assertEqual(analyze(CONFIG)['committed'], 0)
        with self.assertRaises(ValueError): analyze('')

    def test_legal_claims(self):
        for carry in ('0', '1'):
            result = analyze(CONFIG+CLAIM.replace('exact-carry=0', 'exact-carry='+carry)+ALLOC+COMMIT)
            self.assertEqual(result['committed'], 1)

    def test_preallocation_retries(self):
        result = analyze(CONFIG+CLAIM*9+ALLOC+COMMIT)
        self.assertEqual(result['claimed'], 9)
        self.assertEqual(result['committed'], 1)
        self.assertEqual(result['preallocation_retries'], 8)
        self.assertEqual(analyze(CONFIG+(CLAIM+ALLOC+COMMIT)*2)['committed'], 2)

    def test_retries_cannot_hide_started_or_changed_work(self):
        for text in (CONFIG+CLAIM+ALLOC+CLAIM+COMMIT,
                     CONFIG+CLAIM+CLAIM.replace('incoming-pages=400', 'incoming-pages=401')+ALLOC+COMMIT,
                     CONFIG+CLAIM+COMMIT,
                     CONFIG+CLAIM+ALLOC+ALLOC+COMMIT,
                     CONFIG+CLAIM+ALLOC.replace('56', '55')+COMMIT):
            with self.assertRaises(ValueError): analyze(text)

    def test_reject_bad_claims(self):
        for text in (CONFIG+CLAIM, CONFIG+COMMIT, CONFIG+CLAIM+ALLOC+COMMIT+COMMIT,
                     CONFIG+CLAIM.replace('incoming-pages=400', 'incoming-pages=399')+ALLOC+COMMIT,
                     CONFIG+CLAIM.replace('destination-tier=4', 'destination-tier=5')+ALLOC+COMMIT,
                     CONFIG+CLAIM.replace('resident-pages=100', 'resident-pages=0')+ALLOC+COMMIT,
                     CONFIG+CLAIM.replace('existing-id-window=2', 'existing-id-window=3')+ALLOC+COMMIT):
            with self.assertRaises(ValueError): analyze(text)


class Attribution(unittest.TestCase):
    def test_completed_other_merge_between_retries_is_legal(self):
        # The pkljpskx/h7pi3mmj shape: claim, L0 merge allocates, claim, fold allocates,
        # L0 merge completes, fold completes and commits.
        text = CONFIG+CLAIM+OTHER+CLAIM*4+ALLOC+OTHER_DONE+OWN_DONE+COMMIT
        result = analyze(text)
        fold, = result['completed_folds']
        self.assertEqual(len(fold['attempt_offsets']), 5)
        self.assertEqual([a['output'] for a in fold['other_merge_allocations']], [36])
        with self.assertRaises(ValueError): frozen.analyze(text)

    def test_completion_may_follow_the_commit(self):
        analyze(CONFIG+CLAIM+OTHER+CLAIM+ALLOC+OWN_DONE+COMMIT+OTHER_DONE)

    def test_unfinished_or_released_allocation_is_rejected(self):
        # An abandoned started attempt allocates, releases the id (no completion), retries.
        for text in (CONFIG+CLAIM+OTHER+CLAIM+ALLOC+OWN_DONE+COMMIT,
                     CONFIG+CLAIM+ALLOC.replace('56', '55')+CLAIM+ALLOC+OWN_DONE+COMMIT,
                     # the id is reallocated before a completion: the first attempt stays unpaired
                     CONFIG+CLAIM+OTHER+CLAIM+ALLOC+OTHER+OTHER_DONE+OWN_DONE+COMMIT):
            with self.assertRaises(ValueError) as caught: analyze(text)
            self.assertIn('unattributed', str(caught.exception))

    def test_own_completion_does_not_excuse_a_later_retry(self):
        for text in (CONFIG+CLAIM+ALLOC+CLAIM+OWN_DONE+COMMIT,
                     CONFIG+CLAIM+OTHER+ALLOC+OTHER_DONE+CLAIM+OWN_DONE+COMMIT):
            with self.assertRaises(ValueError): analyze(text)

    def test_other_merge_after_last_attempt_is_ignored_as_before(self):
        analyze(CONFIG+CLAIM+CLAIM+ALLOC+OTHER+OWN_DONE+COMMIT)


@unittest.skipUnless(all(pathlib.Path(p, 'run.log').exists() for p in RUNS.values()), 'run logs absent')
class RecordedRuns(unittest.TestCase):
    def test_recorded_runs(self):
        for name, root in RUNS.items():
            text = pathlib.Path(root, 'run.log').read_text()
            result = analyze(text)
            if name in ('h7pi3mmj', 'pkljpskx'):
                with self.assertRaises(ValueError): frozen.analyze(text)
                fold, = result['completed_folds']
                self.assertEqual(fold['commit'], (3, 56, 57))
                self.assertEqual([a['output'] for a in fold['other_merge_allocations']], [36])
            else:
                old = json.loads(pathlib.Path(root, 'fold-policy.json').read_text())
                self.assertEqual(old, json.loads(json.dumps(frozen.analyze(text))))
                for fold in result['completed_folds']:
                    self.assertEqual(fold.pop('other_merge_allocations'), [])
                self.assertEqual(json.loads(json.dumps(result)), old, name)


class PacketBinding(unittest.TestCase):
    def test_launcher_binds_corrected_checker_without_mutating_frozen_helper(self):
        import hashlib
        import shutil
        import tempfile
        import run_fix
        frozen_helper = run_fix.growth.c.base.F_ROOT/'runs/F-on/verify_fold_policy.py'
        before = frozen_helper.stat()
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root/'helpers').mkdir()
            shutil.copy2(frozen_helper, root/'helpers/verify_fold_policy.py')
            run_fix.bind_corrected_fold_checker(root)
            self.assertEqual((root/'helpers/verify_fold_policy.py').read_bytes(),
                             (HERE/'verify_fold_policy.py').read_bytes())
            with self.assertRaises(AssertionError):  # a second bind finds no frozen copy
                run_fix.bind_corrected_fold_checker(root)
        after = frozen_helper.stat()
        self.assertEqual((before.st_ino, before.st_mtime_ns, before.st_size),
                         (after.st_ino, after.st_mtime_ns, after.st_size))
        self.assertEqual(hashlib.sha256(frozen_helper.read_bytes()).hexdigest(), FROZEN_SHA256)


if __name__ == '__main__':
    unittest.main()
