#!/usr/bin/env python3
"""Cold-page I/O accounting on actual learned-model event traces.

This is a storage cost simulation, not a native Axiom or device benchmark.
Model coverage comes only from exported exact model decisions. No probability
is substituted for certification. Physical layout and read amplification are
explicit scenarios; no engine resources or settings are changed.
"""
import argparse
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path

PAGE_BYTES = 4096
PAGE_HEADER_BYTES = 2
SCAN_REQUEST_PAGES = 4
RECORD_HEADER_BYTES = 16  # Explicit illustrative encoding overhead, not native serialization.
CAPTURE_METADATA_BYTES = 32  # Additional illustrative per-captured-key ownership.
LAYOUTS = (
    dict(name='key_only_lower_bound', value_bytes=0, scan_amplification=1, point_amplification=1),
    dict(name='inline_128', value_bytes=128, scan_amplification=1, point_amplification=1),
    dict(name='inline_128_scan_4x', value_bytes=128, scan_amplification=4, point_amplification=1),
    dict(name='inline_128_point_2x', value_bytes=128, scan_amplification=1, point_amplification=2),
)
PROFILES = ('uniform_live', 'recent_hot')
STRATEGIES = ('direct_cold', 'full_scan_rebuild', 'reconstruct_capture', 'reconstruct_spooled_delta',
              'full_scan_capture_answers', 'reconstruct_capture_answers', 'buffer_only')

@dataclass
class IO:
    pages: int = 0
    requests: int = 0
    def plus(self, other):
        return IO(self.pages + other.pages, self.requests + other.requests)
    def scaled(self, multiplier):
        return IO(self.pages * multiplier, self.requests * multiplier)
    def record(self):
        return dict(pages=self.pages, requests=self.requests, bytes=self.pages * PAGE_BYTES)


def range_io(first, last):
    count = max(0, last - first + 1)
    return IO(count, (count + SCAN_REQUEST_PAGES - 1) // SCAN_REQUEST_PAGES)


def selected_io(pages):
    """Deduplicate pages within one rebuild, coalesce contiguous pages only."""
    ordered = sorted(set(pages))
    result = IO()
    if not ordered:
        return result
    first = last = ordered[0]
    for page in ordered[1:]:
        if page != last + 1:
            result = result.plus(range_io(first, last))
            first = page
        last = page
    return result.plus(range_io(first, last))


class Layout:
    def __init__(self, spec, keys, initial):
        self.spec = spec
        self.keys = keys
        self.end = 0
        self.extents = {}
        for key in sorted(initial, key=lambda key: keys[key]['rank']):
            self.allocate(key)
        self.startup = self.full_scan()
        self.maintenance_full = IO()
        self.maintenance_unknown = IO()
        self.spool_read = IO()
        self.spool_write = IO()
        self.probes = {profile: dict(queries=0, certified=0, direct=IO(), fallback=IO(), avoided=IO(), captured_proofs=0, captured_total=0, capture_only_avoided=IO(), capture_only_fallback=IO(), combined_certified=0, combined_fallback=IO(), combined_avoided=IO()) for profile in PROFILES}
        self.timeline = []

    def allocate(self, key):
        if key in self.extents:  # Explicit single-version slot reuse on reinsertion.
            return
        size = self.keys[key]['length'] + RECORD_HEADER_BYTES + self.spec['value_bytes']
        capacity = PAGE_BYTES - PAGE_HEADER_BYTES
        self.extents[key] = (self.end // capacity, (self.end + size - 1) // capacity)
        self.end += size

    def pages(self, key):
        first, last = self.extents[key]
        return range(first, last + 1)

    def full_scan(self):
        count = (self.end + PAGE_BYTES - PAGE_HEADER_BYTES - 1) // (PAGE_BYTES - PAGE_HEADER_BYTES)
        return range_io(0, count - 1).scaled(self.spec['scan_amplification'])

    def query(self, profile, key, certified, captured=False):
        state = self.probes[profile]
        pages = len(self.pages(key)) * self.spec['point_amplification']
        cost = IO(pages, pages)  # One cold 4 KiB request per required point page.
        state['queries'] += 1
        state['certified'] += certified
        state['direct'] = state['direct'].plus(cost)
        arm = 'avoided' if certified else 'fallback'
        state[arm] = state[arm].plus(cost)
        combined = certified or captured
        state['captured_proofs'] += captured and not certified
        state['captured_total'] += captured
        capture_arm = 'capture_only_avoided' if captured else 'capture_only_fallback'
        state[capture_arm] = state[capture_arm].plus(cost)
        state['combined_certified'] += combined
        combined_arm = 'combined_avoided' if combined else 'combined_fallback'
        state[combined_arm] = state[combined_arm].plus(cost)

    def rebuild(self, seq, unknown_to_fetch, spool_bytes, model_bytes):
        full = self.full_scan()
        sparse = selected_io(page for key in unknown_to_fetch for page in self.pages(key)).scaled(self.spec['scan_amplification'])
        delta_pages = math.ceil(spool_bytes / PAGE_BYTES)
        delta = range_io(0, delta_pages - 1)
        self.maintenance_full = self.maintenance_full.plus(full)
        self.maintenance_unknown = self.maintenance_unknown.plus(sparse)
        self.spool_read = self.spool_read.plus(delta)
        self.spool_write = self.spool_write.plus(delta)
        self.timeline.append(dict(seq=seq, fetched_unknown_keys=len(unknown_to_fetch), full_scan=full.record(),
                                  unknown_fetch=sparse.record(), spool=delta.record(), model_requested_bytes=model_bytes,
                                  profiles={p: dict(queries=s['queries'], certified=s['certified'], avoided_pages=s['avoided'].pages)
                                            for p, s in self.probes.items()}))


def evaluate(trace_path):
    digest = hashlib.sha256()
    config = None
    keys = None
    live = set()
    pending = set()
    pending_payload = 0
    capture_peak_payload = capture_peak_with_metadata = 0
    model_peak_requested = 0
    last_seq = 0
    rebuild_seq = 0
    mutations = rebuilds = spool_bytes = 0
    initial_seen = False
    summary = None
    query_counts = {p: 0 for p in PROFILES}
    per_sequence = {p: 0 for p in PROFILES}
    layouts = []
    with trace_path.open('rb') as source:
        for raw in source:
            digest.update(raw)
            event = json.loads(raw)
            kind = event['type']
            assert summary is None, 'events after summary'
            if kind == 'header':
                assert config is None and event['schema_version'] == 1
                config = event['config']
                source_trace = event['source_trace_fnv1a64']
                assert config['lookups_per_update'] == 9
                if config['entries'] >= 8000:
                    assert (config['merge_every'], config['block_entries'], config['degree'], config['candidate_radius'], config['max_key_bytes']) == (250,64,3,2,4096)
            elif kind == 'keys':
                assert config is not None and keys is None
                keys = {k['id']: k for k in event['keys']}
                assert len(keys) == len(event['keys'])
                assert set(k['rank'] for k in keys.values()) == set(range(len(keys)))
                assert all(0 <= k['length'] <= config['max_key_bytes'] for k in keys.values())
            elif kind == 'initial':
                assert not initial_seen and keys is not None
                live = set(event['live'])
                assert len(live) == len(event['live']) == config['entries'] and live <= keys.keys()
                initial_seen = True
                layouts = [Layout(spec, keys, live) for spec in LAYOUTS]
                model_peak_requested = event['model_requested_bytes']
            elif kind == 'U':
                assert initial_seen and event['seq'] == last_seq + 1
                if last_seq:
                    assert all(n == config['lookups_per_update'] for n in per_sequence.values())
                assert last_seq % config['merge_every'] or last_seq == rebuild_seq
                per_sequence = {p: 0 for p in PROFILES}
                last_seq = event['seq']
                key = event['id']
                present = event['present']
                assert key in keys and isinstance(present, bool) and (key in live) != present
                if present:
                    live.add(key)
                    if key not in pending:
                        pending.add(key)
                        pending_payload += keys[key]['length']
                    for layout in layouts:
                        layout.allocate(key)
                else:
                    live.remove(key)
                    if key in pending:
                        pending.remove(key)
                        pending_payload -= keys[key]['length']
                capture_peak_payload = max(capture_peak_payload, pending_payload)
                capture_peak_with_metadata = max(capture_peak_with_metadata, pending_payload + len(pending) * CAPTURE_METADATA_BYTES)
                spool_bytes += keys[key]['length'] + RECORD_HEADER_BYTES
                mutations += 1
            elif kind == 'Q':
                assert event['seq'] == last_seq and event['id'] in live
                profile = event['profile']
                assert profile in PROFILES and isinstance(event['certified'], bool)
                per_sequence[profile] += 1
                query_counts[profile] += 1
                for layout in layouts:
                    layout.query(profile, event['id'], event['certified'], event['id'] in pending)
            elif kind == 'R':
                assert event['seq'] == last_seq and event['seq'] > rebuild_seq
                assert all(n == config['lookups_per_update'] for n in per_sequence.values())
                assert set(event['live']) == live and len(event['live']) == len(live)
                unknown = set(event['uncertified'])
                assert len(unknown) == len(event['uncertified']) and unknown <= live
                assert set(event['pending_insert']) == pending
                assert event['certified_before'] == len(live) - len(unknown)
                assert 0 <= event['certified_after'] <= len(live)
                to_fetch = unknown - pending
                for layout in layouts:
                    layout.rebuild(last_seq, to_fetch, spool_bytes, event['model_requested_after'])
                model_peak_requested = max(model_peak_requested, event['model_requested_before'], event['model_requested_after'])
                pending.clear()
                pending_payload = spool_bytes = 0
                rebuild_seq = last_seq
                rebuilds += 1
            elif kind == 'summary':
                summary = event
                assert event['status'] == 'PASS' and event['false_positives'] == event['correctness_errors'] == 0
                assert event['source_trace_fnv1a64'] == source_trace
            else:
                raise AssertionError('unknown event type: ' + str(kind))
    assert summary is not None and initial_seen
    assert mutations == config['mutations'] and last_seq == rebuild_seq and not pending and not spool_bytes
    assert rebuilds == math.ceil(mutations / config['merge_every'])
    assert all(n == mutations * config['lookups_per_update'] for n in query_counts.values())
    assert summary['updates'] == mutations and summary['queries'] == sum(query_counts.values()) and summary['rebuilds'] == rebuilds
    assert summary['uniform_certified'] == layouts[0].probes['uniform_live']['certified']
    assert summary['hot_certified'] == layouts[0].probes['recent_hot']['certified']
    scenarios = []
    for layout in layouts:
        for profile, probes in layout.probes.items():
            for strategy in STRATEGIES:
                direct = strategy == 'direct_cold'
                buffered_answers = strategy in ('full_scan_capture_answers', 'reconstruct_capture_answers')
                buffer_only = strategy == 'buffer_only'
                has_model = not direct and not buffer_only
                covered_count = probes['captured_total'] if buffer_only else probes['combined_certified' if buffered_answers else 'certified']
                startup = layout.startup if has_model else IO()
                maintenance = (layout.maintenance_full if strategy in ('full_scan_rebuild', 'full_scan_capture_answers') else
                               layout.maintenance_unknown if has_model else IO())
                spool_read = layout.spool_read if strategy == 'reconstruct_spooled_delta' else IO()
                spool_write = layout.spool_write if strategy == 'reconstruct_spooled_delta' else IO()
                reads = probes['direct'] if direct else probes['capture_only_fallback' if buffer_only else 'combined_fallback' if buffered_answers else 'fallback']
                subsequent = reads.plus(maintenance).plus(spool_read)
                total = subsequent.plus(startup)
                avoided = IO() if direct else probes['capture_only_avoided' if buffer_only else 'combined_avoided' if buffered_answers else 'avoided']
                baseline = probes['direct']
                maintenance_with_spill = maintenance.plus(spool_read)
                def threshold(cost, saved, unit):
                    saving_per_probe = getattr(saved, unit) / probes['queries']
                    return (getattr(cost, unit) / mutations / saving_per_probe) if saving_per_probe else None
                scenarios.append(dict(layout=layout.spec, profile=profile, strategy=strategy,
                    probes=probes['queries'], certified_probes=0 if direct else covered_count,
                    model_certified_probes=probes['certified'] if has_model else 0,
                    additional_captured_key_proofs=probes['captured_total'] if buffer_only else probes['captured_proofs'] if buffered_answers else 0,
                    certification_fraction=0 if direct else covered_count/probes['queries'],
                    direct_baseline=baseline.record(), fk_reads=reads.record(), avoided_fk_reads=avoided.record(),
                    startup_reads=startup.record(), rebuild_reads=maintenance.record(), delta_reads=spool_read.record(),
                    delta_writes=spool_write.record(), subsequent_reads=subsequent.record(), total_reads=total.record(),
                    total_read_write_pages=total.pages+spool_write.pages,
                    total_read_write_requests=total.requests+spool_write.requests,
                    read_pages_saved=baseline.pages-total.pages, read_requests_saved=baseline.requests-total.requests,
                    read_page_saving_fraction=(baseline.pages-total.pages)/baseline.pages,
                    read_request_saving_fraction=(baseline.requests-total.requests)/baseline.requests,
                    subsequent_page_saving_fraction=(baseline.pages-subsequent.pages)/baseline.pages,
                    break_even_fk_probes_per_mutation_pages=threshold(maintenance_with_spill, avoided, 'pages'),
                    break_even_fk_probes_per_mutation_pages_with_startup=threshold(maintenance_with_spill.plus(startup), avoided, 'pages'),
                    break_even_fk_probes_per_mutation_requests=threshold(maintenance_with_spill, avoided, 'requests'),
                    model_peak_requested_bytes=model_peak_requested if has_model else 0,
                    capture_peak_key_payload_bytes=capture_peak_payload if strategy in ('reconstruct_capture','full_scan_capture_answers','reconstruct_capture_answers','buffer_only') else 0,
                    capture_peak_with_assumed_metadata_bytes=capture_peak_with_metadata if strategy in ('reconstruct_capture','full_scan_capture_answers','reconstruct_capture_answers','buffer_only') else 0,
                    selective_locator_cost_not_included=strategy in ('reconstruct_capture','reconstruct_spooled_delta','reconstruct_capture_answers'),
                    break_even_fk_probes_per_mutation_total_io_pages=threshold(maintenance_with_spill.plus(spool_write).plus(startup), avoided, 'pages'),
                    initial_training_charged=has_model))
    return dict(status='PASS', schema='learned-disk-simulation-v1', config=config,
                source_trace_fnv1a64=source_trace, mutation_fnv1a64=summary['mutation_fnv1a64'],
                export_query_fnv1a64=summary['export_query_fnv1a64'], trace_sha256=digest.hexdigest(),
                counts=dict(mutations=mutations,rebuilds=rebuilds,queries=query_counts,scenarios=len(scenarios)),
                correctness=dict(false_positives=0,correctness_errors=0), scenarios=scenarios,
                maintenance_timeline=[dict(layout=l.spec,epochs=l.timeline) for l in layouts],
                assumptions=dict(page_bytes=PAGE_BYTES,page_header_bytes=PAGE_HEADER_BYTES,
                    record_header_bytes=RECORD_HEADER_BYTES,scan_request_pages=SCAN_REQUEST_PAGES,
                    cold_data_cache=True,resident_routing_metadata=True,
                    storage='Initially sorted packed single-version records; genuinely new keys append; reinsertion reuses its slot; deleted slots remain. Idealized addressing, not actual Axiom run placement.',
                    point_reads='One 4 KiB request per record page; no caching or sharing across FK probes.',
                    maintenance_reads='Deduplicate needed pages and batch contiguous spans up to four pages per read. Full scans include all allocated slots. Explicit amplification sensitivities are models, not changed native configurations.',
                    selective_locator='Optimistic lower bound: exact identities and physical extents of unsupported keys are supplied by the trace oracle. Discovering/maintaining this locator and its memory/I/O costs are not implemented or charged; without such a mechanism a full scan may still be required.',
                    coverage='All strategies share identical actual learned-model certified/UNKNOWN decisions. The explicit capture_answers variants also prove exact identity in the charged pending full-key buffer; they do not improve model coverage. Trace IDs stand for exporter-validated unique actual bytes, not a compact accelerator identity encoding. Capture/regeneration fetches every unsupported key not already captured, preserving full rebuild input.',
                    captured_proofs='Simulation only: requires committed-key visibility, exact equality against retained full key bytes, deletion invalidation and source-floor handling in native integration. Buffer expires at every rebuild. The forced-cold baseline includes recent writes; a real database may already serve these from memtables, reducing or eliminating this buffer benefit. No CPU cost or native transactional proof is measured.',
                    durability='Shared parent writes/WAL excluded equally. Optional private delta spool charges separate reads+writes. No persisted model checkpoint; startup scan is charged again after any restart.',
                    limitations='Not device measurements, throughput, latency, native FK/MVCC qualification, WAL/compaction simulation, or proof that scanned and captured keys can be published safely without database integration.'))


def self_test():
    assert selected_io([0,0,1,2,3,4,7,9,10]).record() == dict(pages=8,requests=4,bytes=32768)
    assert selected_io([]) == IO()
    keys={0:dict(rank=0,length=4078),1:dict(rank=1,length=1)}
    layout=Layout(LAYOUTS[0],keys,{0,1})
    assert list(layout.pages(0)) == [0] and list(layout.pages(1)) == [1]
    layout.query('uniform_live',0,True);layout.query('uniform_live',1,False)
    assert layout.probes['uniform_live']['direct']==IO(2,2)
    assert layout.probes['uniform_live']['avoided']==IO(1,1)
    assert layout.probes['uniform_live']['fallback']==IO(1,1)
    previous=layout.end;layout.allocate(0);assert layout.end==previous
    layout.rebuild(250,{0},4097,10)
    assert layout.maintenance_full.pages==2 and layout.maintenance_unknown.pages==1
    assert layout.spool_read.pages==layout.spool_write.pages==2
    assert layout.spool_read.requests==1
    print('DISK_SIMULATOR_SELF_TEST_PASS')


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--trace',type=Path);p.add_argument('--output',type=Path)
    p.add_argument('--self-test',action='store_true')
    args=p.parse_args()
    if args.self_test:self_test();return
    if not args.trace or not args.output:p.error('--trace and --output required')
    result=evaluate(args.trace)
    args.output.write_text(json.dumps(result,indent=2,sort_keys=True,allow_nan=False)+'\n')
    print(json.dumps(dict(status='PASS',counts=result['counts'])))

if __name__=='__main__':main()
