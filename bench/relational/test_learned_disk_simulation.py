#!/usr/bin/env python3
"""Independent, hand-calculated accounting fixtures; no native database runs."""
import json
from pathlib import Path
import tempfile
import unittest

import research_learned_disk_simulation as sim


def fixture_events(all_unknown=False):
    """Four changes, two rebuilds, one physical page, two live keys."""
    events = [
        dict(type='header', schema_version=1, source_trace_fnv1a64='source',
             config=dict(entries=2, mutations=4, merge_every=2,
                         lookups_per_update=9, max_key_bytes=4096)),
        dict(type='keys', keys=[dict(id=i, rank=i, length=1) for i in range(3)]),
        dict(type='initial', live=[0, 1], model_requested_bytes=100),
    ]
    # Queries follow each update. Fresh insertions remain UNKNOWN until rebuild.
    for seq, key, present, query_key in (
            (1, 0, False, 1), (2, 2, True, 2),
            (3, 1, False, 2), (4, 0, True, 0)):
        events.append(dict(type='U', seq=seq, id=key, present=present))
        accepted = not all_unknown and seq in (1, 3)
        for profile in sim.PROFILES:
            for _ in range(9):
                events.append(dict(type='Q', seq=seq, profile=profile,
                                   id=query_key, certified=accepted))
        if seq % 2 == 0:
            live = [1, 2] if seq == 2 else [0, 2]
            pending = [2] if seq == 2 else [0]
            unknown = live if all_unknown else pending
            events.append(dict(type='R', seq=seq, live=live,
                               uncertified=unknown, pending_insert=pending,
                               certified_before=len(live)-len(unknown),
                               certified_after=0 if all_unknown else 2,
                               model_requested_before=80+10*seq,
                               model_requested_after=100+10*seq))
    events.append(dict(type='summary', status='PASS', updates=4, queries=72,
                       rebuilds=2, uniform_certified=0 if all_unknown else 18,
                       hot_certified=0 if all_unknown else 18,
                       false_positives=0, correctness_errors=0,
                       source_trace_fnv1a64='source', mutation_fnv1a64='mutation',
                       export_query_fnv1a64='query'))
    return events


def evaluate_events(events):
    with tempfile.TemporaryDirectory(prefix='learned-disk-accounting-') as directory:
        path = Path(directory) / 'trace.jsonl'
        path.write_text(''.join(json.dumps(event) + '\n' for event in events))
        return sim.evaluate(path)


def scenario(result, strategy, profile='uniform_live', layout='key_only_lower_bound'):
    return next(row for row in result['scenarios']
                if row['strategy'] == strategy and row['profile'] == profile
                and row['layout']['name'] == layout)


class DiskAccountingTests(unittest.TestCase):
    def test_exact_page_boundary_and_crossing(self):
        # Usable payload is 4094. First record is exactly 4094 bytes.
        keys = {0: dict(rank=0, length=4078), 1: dict(rank=1, length=1)}
        layout = sim.Layout(sim.LAYOUTS[0], keys, {0, 1})
        self.assertEqual(list(layout.pages(0)), [0])
        self.assertEqual(list(layout.pages(1)), [1])
        self.assertEqual(layout.startup, sim.IO(2, 1))
        # One extra byte makes the first record span two pages; second shares page1.
        keys[0]['length'] = 4079
        crossing = sim.Layout(sim.LAYOUTS[0], keys, {0, 1})
        self.assertEqual(list(crossing.pages(0)), [0, 1])
        self.assertEqual(list(crossing.pages(1)), [1])
        crossing.query('uniform_live', 0, False)
        self.assertEqual(crossing.probes['uniform_live']['fallback'], sim.IO(2, 2))

    def test_maintenance_deduplicates_but_queries_stay_cold(self):
        keys = {i: dict(rank=i, length=1) for i in range(2)}
        layout = sim.Layout(sim.LAYOUTS[0], keys, {0, 1})
        layout.query('uniform_live', 0, False)
        layout.query('uniform_live', 0, False)
        layout.query('uniform_live', 1, False)
        self.assertEqual(layout.probes['uniform_live']['direct'], sim.IO(3, 3))
        layout.rebuild(1, {0, 1}, 0, 100)
        self.assertEqual(layout.maintenance_unknown, sim.IO(1, 1))
        self.assertEqual(layout.maintenance_full, sim.IO(1, 1))
        layout.rebuild(2, {0, 1}, 0, 100)
        self.assertEqual(layout.maintenance_unknown, sim.IO(2, 2))

    def test_contiguous_batching_and_disconnected_extents(self):
        # Five contiguous pages need two requests; isolated7 one; pair9,10 one.
        self.assertEqual(sim.selected_io([0, 0, 1, 2, 3, 4, 7, 9, 10]), sim.IO(8, 4))
        self.assertEqual(sim.selected_io([]), sim.IO())
        self.assertEqual(sim.range_io(0, -1), sim.IO())

    def test_capture_excludes_pending_and_charges_startup(self):
        result = evaluate_events(fixture_events())
        direct = scenario(result, 'direct_cold')
        full = scenario(result, 'full_scan_rebuild')
        capture = scenario(result, 'reconstruct_capture')
        for row in (direct, full, capture):
            self.assertEqual(row['direct_baseline']['pages'], 36)
            self.assertEqual(row['direct_baseline']['requests'], 36)
        self.assertEqual(direct['total_reads']['pages'], 36)
        self.assertEqual(direct['startup_reads']['pages'], 0)
        self.assertEqual(full['fk_reads']['pages'], 18)
        self.assertEqual(full['avoided_fk_reads']['pages'], 18)
        self.assertEqual(full['startup_reads']['pages'], 1)
        self.assertEqual(full['rebuild_reads']['pages'], 2)
        self.assertEqual(full['total_reads']['pages'], 21)
        self.assertEqual(full['read_pages_saved'], 15)
        self.assertEqual(capture['rebuild_reads']['pages'], 0)
        self.assertEqual(capture['total_reads']['pages'], 19)
        self.assertEqual(capture['total_reads']['bytes'], 19*4096)
        self.assertEqual(capture['capture_peak_key_payload_bytes'], 1)
        self.assertEqual(capture['capture_peak_with_assumed_metadata_bytes'], 33)
        self.assertEqual(capture['model_peak_requested_bytes'], 140)
        # Maintenance2 / mutations4 / saved-pages-per-query0.5 = 1.
        self.assertEqual(full['break_even_fk_probes_per_mutation_pages'], 1)
        self.assertEqual(full['break_even_fk_probes_per_mutation_pages_with_startup'], 1.5)

    def test_spool_read_and_write_and_partial_last_page(self):
        result = evaluate_events(fixture_events())
        spool = scenario(result, 'reconstruct_spooled_delta')
        # Each epoch writes and later reads34 bytes, rounded separately to one page.
        self.assertEqual(spool['delta_reads']['pages'], 2)
        self.assertEqual(spool['delta_writes']['pages'], 2)
        self.assertEqual(spool['delta_reads']['requests'], 2)
        self.assertEqual(spool['delta_writes']['requests'], 2)
        self.assertEqual(spool['total_reads']['pages'], 21)
        self.assertEqual(spool['total_read_write_pages'], 23)
        layout = sim.Layout(sim.LAYOUTS[0], {0: dict(rank=0, length=1)}, {0})
        layout.rebuild(1, set(), 4097, 100)
        self.assertEqual(layout.spool_read, sim.IO(2, 1))
        self.assertEqual(layout.spool_write, sim.IO(2, 1))

    def test_no_coverage_cannot_beat_cold_direct(self):
        result = evaluate_events(fixture_events(all_unknown=True))
        for row in result['scenarios']:
            # Exact captured bytes provide a separate proof even with zero learned
            # coverage; this guard applies to the original model-only policies.
            if row['strategy'] in ('direct_cold', 'buffer_only', 'full_scan_capture_answers',
                                   'reconstruct_capture_answers'):
                continue
            self.assertEqual(row['certified_probes'], 0)
            self.assertEqual(row['avoided_fk_reads']['pages'], 0)
            self.assertGreater(row['startup_reads']['pages'], 0)
            self.assertGreater(row['rebuild_reads']['pages'], 0)
            self.assertGreater(row['total_reads']['pages'], row['direct_baseline']['pages'])
            self.assertIsNone(row['break_even_fk_probes_per_mutation_pages'])
        capture = scenario(result, 'reconstruct_capture')
        self.assertEqual(capture['rebuild_reads']['pages'], 2)
        self.assertEqual(capture['total_reads']['pages'], 39)

    def test_pending_answers_are_additional_exact_proofs(self):
        result = evaluate_events(fixture_events())
        full = scenario(result, 'full_scan_capture_answers')
        selective = scenario(result, 'reconstruct_capture_answers')
        for row in (full, selective):
            self.assertEqual(row['model_certified_probes'], 18)
            self.assertEqual(row['additional_captured_key_proofs'], 18)
            self.assertEqual(row['certified_probes'], 36)
            self.assertEqual(row['avoided_fk_reads']['pages'], 36)
            self.assertEqual(row['fk_reads']['pages'], 0)
            self.assertEqual(row['capture_peak_key_payload_bytes'], 1)
            self.assertEqual(row['capture_peak_with_assumed_metadata_bytes'], 33)
        self.assertEqual(full['rebuild_reads']['pages'], 2)
        self.assertEqual(full['total_reads']['pages'], 3)
        self.assertFalse(full['selective_locator_cost_not_included'])
        self.assertEqual(selective['rebuild_reads']['pages'], 0)
        self.assertEqual(selective['total_reads']['pages'], 1)
        self.assertTrue(selective['selective_locator_cost_not_included'])
        # Original policies still use only learned acceptance from the same trace.
        self.assertEqual(scenario(result, 'full_scan_rebuild')['fk_reads']['pages'], 18)

    def test_pending_proofs_expire_at_rebuild_without_model_improvement(self):
        result = evaluate_events(fixture_events(all_unknown=True))
        for strategy in ('full_scan_capture_answers', 'reconstruct_capture_answers'):
            row = scenario(result, strategy)
            # seq2 andseq4 each have9 queries to a newly captured key. seq3
            # queries the key inserted atseq2, whose capture expired at rebuild.
            self.assertEqual(row['model_certified_probes'], 0)
            self.assertEqual(row['additional_captured_key_proofs'], 18)
            self.assertEqual(row['certified_probes'], 18)
            self.assertEqual(row['fk_reads']['pages'], 18)
            self.assertEqual(row['rebuild_reads']['pages'], 2)
            self.assertEqual(row['total_reads']['pages'], 21)
        old = scenario(result, 'reconstruct_capture')
        self.assertEqual(old['additional_captured_key_proofs'], 0)
        self.assertEqual(old['total_reads']['pages'], 39)

    def test_buffer_only_has_no_training_or_source_maintenance(self):
        for all_unknown in (False, True):
            with self.subTest(all_unknown=all_unknown):
                row = scenario(evaluate_events(fixture_events(all_unknown)), 'buffer_only')
                # Only the18 probes before capture expiry are answered, regardless
                # of whether a separate learned model could answer the other18.
                self.assertEqual(row['model_certified_probes'], 0)
                self.assertEqual(row['additional_captured_key_proofs'], 18)
                self.assertEqual(row['certified_probes'], 18)
                self.assertEqual(row['fk_reads']['pages'], 18)
                self.assertEqual(row['avoided_fk_reads']['pages'], 18)
                self.assertEqual(row['total_reads']['pages'], 18)
                self.assertEqual(row['total_read_write_pages'], 18)
                self.assertEqual(row['capture_peak_key_payload_bytes'], 1)
                self.assertEqual(row['capture_peak_with_assumed_metadata_bytes'], 33)
                self.assertEqual(row['model_peak_requested_bytes'], 0)
                self.assertFalse(row['initial_training_charged'])
                self.assertFalse(row['selective_locator_cost_not_included'])
                for name in ('startup_reads', 'rebuild_reads', 'delta_reads', 'delta_writes'):
                    self.assertEqual(row[name], dict(pages=0, requests=0, bytes=0))

    def test_pending_insert_delete_then_reinsert(self):
        events = fixture_events(all_unknown=True)
        updates = {1: (2, True), 2: (2, False), 3: (0, False), 4: (2, True)}
        query_keys = {1: 2, 2: 0, 3: 1, 4: 2}
        for event in events:
            if event['type'] == 'U':
                event['id'], event['present'] = updates[event['seq']]
            elif event['type'] == 'Q':
                event['id'] = query_keys[event['seq']]
            elif event['type'] == 'R':
                event['live'] = [0, 1] if event['seq'] == 2 else [1, 2]
                event['uncertified'] = event['live'][:]
                event['pending_insert'] = [] if event['seq'] == 2 else [2]
        result = evaluate_events(events)
        row = scenario(result, 'reconstruct_capture_answers')
        self.assertEqual(row['model_certified_probes'], 0)
        self.assertEqual(row['additional_captured_key_proofs'], 18)
        self.assertEqual(row['capture_peak_key_payload_bytes'], 1)
        buffer = scenario(result, 'buffer_only')
        self.assertEqual(buffer['model_certified_probes'], 0)
        self.assertEqual(buffer['additional_captured_key_proofs'], 18)
        self.assertEqual(buffer['total_reads']['pages'], 18)
        self.assertEqual(buffer['rebuild_reads']['pages'], 0)
        epochs = next(item['epochs'] for item in result['maintenance_timeline']
                      if item['layout']['name'] == 'key_only_lower_bound')
        self.assertEqual([epoch['fetched_unknown_keys'] for epoch in epochs], [2, 1])

    def test_read_decomposition_all_scenarios(self):
        result = evaluate_events(fixture_events())
        for row in result['scenarios']:
            for unit in ('pages', 'requests', 'bytes'):
                self.assertEqual(row['fk_reads'][unit] + row['avoided_fk_reads'][unit],
                                 row['direct_baseline'][unit])
                self.assertEqual(row['total_reads'][unit],
                                 row['fk_reads'][unit] + row['startup_reads'][unit]
                                 + row['rebuild_reads'][unit] + row['delta_reads'][unit])
                self.assertEqual(row['subsequent_reads'][unit],
                                 row['total_reads'][unit] - row['startup_reads'][unit])

    def test_reject_deleted_probe_or_wrong_pending_set(self):
        events = fixture_events()
        next(event for event in events if event['type'] == 'Q')['id'] = 0
        with self.assertRaises(AssertionError):
            evaluate_events(events)
        events = fixture_events()
        next(event for event in events if event['type'] == 'R')['pending_insert'] = []
        with self.assertRaises(AssertionError):
            evaluate_events(events)


if __name__ == '__main__':
    unittest.main()
