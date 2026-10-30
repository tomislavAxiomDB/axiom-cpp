#!/usr/bin/env python3
"""Validate and summarize the completed 24-case stable-generator disk packet.

Reads sealed inputs and accepted receipts; never launches a benchmark or changes
engine settings. Ratios are paired within each process, then summarized across
the three seeds. The comparison charges training plus queries and mutations;
shared file preparation, validation and cleanup are reported separately.
"""
from __future__ import annotations

import argparse
from collections import defaultdict
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import re
import statistics

SEEDS = (42001, 42002, 42003)
DATASETS = ('nonlinear_bytes', 'psl', 'random_bytes')
PROFILES = ('uniform_live', 'recent_hot')
IO_FIELDS = ('read_ops', 'read_bytes', 'write_ops', 'write_bytes', 'sync_ops')
PHASES = ('shared_setup', 'training', 'query', 'mutation', 'training_plus_kernel')
PINNED_BUDGETS = {
    'nonlinear_bytes': (277929, 277929, 277929),
    'psl': (69665, 70009, 69529),
    'random_bytes': (2961905, 2961905, 2961905),
}


def check(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def read(path: Path) -> dict:
    return json.loads(path.read_text(), parse_constant=lambda value: (_ for _ in ()).throw(
        ValueError(f'nonfinite JSON constant in {path}: {value}')))


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def match_hash(path: Path, expected: str) -> None:
    check(bool(re.fullmatch(r'[0-9a-f]{64}', expected)), f'invalid SHA256 for {path}')
    check(path.is_file() and not path.is_symlink(), f'missing/nonregular sealed file: {path}')
    check(sha256(path) == expected, f'provenance hash mismatch: {path}')


def near(actual: float, expected: float, label: str) -> None:
    check(math.isfinite(actual) and math.isfinite(expected), f'nonfinite {label}')
    check(math.isclose(actual, expected, rel_tol=1e-9, abs_tol=1e-10),
          f'{label}: {actual} != {expected}')


def count(value: object, label: str) -> None:
    check(isinstance(value, int) and not isinstance(value, bool) and value >= 0,
          f'{label} must be a nonnegative integer')


def expected_matrix() -> set[tuple]:
    short = {(dataset, seed, profile, 1000)
             for dataset in DATASETS for seed in SEEDS for profile in PROFILES}
    long = {('nonlinear_bytes', seed, profile, 16000)
            for seed in SEEDS for profile in PROFILES}
    return short | long


def validate_config(config: dict) -> tuple:
    fixed = dict(entries=8000, merge_every=250, block_entries=64, max_key_bytes=4096,
                 candidate_radius=2, lookups_per_update=9, degree=3)
    check(set(config) == set(fixed) | {'dataset', 'seed', 'profile', 'mutations', 'owned_byte_budget'},
          'unexpected/missing configuration field')
    check(all(config[key] == value for key, value in fixed.items()), 'fixture configuration drift')
    identity = tuple(config[key] for key in ('dataset', 'seed', 'profile', 'mutations'))
    check(identity in expected_matrix(), f'unexpected workload point: {identity}')
    check(config['owned_byte_budget'] == PINNED_BUDGETS[config['dataset']][SEEDS.index(config['seed'])],
          'original resident ownership budget changed')
    return identity


def validate_provenance(packet: Path, manifest: dict, status: dict, summary: dict) -> dict:
    check(manifest['schema'] == 'stable-generator-cold-cost-manifest-v1', 'wrong manifest schema')
    check(status.get('state') == 'COMPLETE' and status.get('status') == 'PASS', 'campaign is not complete PASS')
    check(status.get('completed_cases') == status.get('total_cases') == 24, 'incomplete case counts')
    check(status.get('owned_scratch_directory_removed') is True, 'scratch removal not confirmed')
    check(status.get('current_process') is None and status.get('current_run_id') is None,
          'campaign still records active work')
    check(summary['schema'] == 'stable-generator-cold-cost-summary-v1' and summary['status'] == 'PASS'
          and summary['completed_cases'] == 24 and summary['paired_arms'] == 48, 'invalid runner summary')
    check(manifest.get('engine_configuration_changed') is False, 'engine configuration changed')
    check(manifest.get('external_exclusive_lock_required') == '/mnt/nvme1/.axiom-benchmark.lock',
          'benchmark lock contract changed')
    check(manifest.get('actual_FK_probes_per_update') == 9
          and manifest.get('internal_source_fixture_queries') == 100000, 'query fixture drift')
    check(len(manifest['matrix']) == 24, 'wrong manifest matrix size')
    actual_matrix = [validate_config(config) for config in manifest['matrix']]
    check(len(set(actual_matrix)) == 24 and set(actual_matrix) == expected_matrix(), 'matrix coverage/duplication error')
    scratch = manifest['scratch']
    check(status.get('scratch') == scratch, 'scratch ownership receipt changed')
    scratch_path = Path(scratch['path'])
    check(scratch_path.parent == Path('/mnt/nvme1') and scratch_path.name.startswith('axiom-stable-generator-cost.'),
          'unexpected scratch location')
    check(not scratch_path.exists() and not scratch_path.is_symlink(), 'owned scratch directory still exists')
    count(scratch['device'], 'scratch device'); count(scratch['inode'], 'scratch inode')

    sealed = packet / 'sealed-inputs'
    identity = manifest['identity']
    match_hash(sealed/'research_stable_generator_bench', identity['binary_sha256'])
    match_hash(sealed/'build-manifest.json', identity['build_manifest_sha256'])
    match_hash(sealed/'external/xxhash.h', identity['xxhash']['sha256'])
    match_hash(sealed/'data/public_suffix_list.dat', identity['corpus_sha256'])
    match_hash(sealed/'data/publicsuffix-copyright', identity['corpus_license_sha256'])
    required_sources = {
        'bench/relational/research_stable_generator_bench.cpp',
        'bench/relational/research_stable_generator_membership.h',
        'bench/relational/research_stable_generator_tests.h',
        'bench/relational/research_cold_key_store.h',
        'bench/relational/research_cold_key_store_tests.h',
        'bench/relational/run_stable_generator_cost.py',
    }
    check(required_sources <= identity['sources'].keys(), 'missing essential sealed source')
    for name, digest in identity['sources'].items():
        relative = Path(name)
        check(not relative.is_absolute() and '..' not in relative.parts, 'unsafe sealed source path')
        match_hash(sealed/relative, digest)
    build = read(sealed/'build-manifest.json')
    matches = [record for record in build['builds'] if record.get('binary_sha256') == identity['binary_sha256']]
    check(len(matches) == 1 and matches[0] == manifest['compiler_and_flags'] and matches[0].get('command'),
          'binary/build-command linkage failed')
    check(build['compiler'] == manifest['compiler_identity'], 'compiler identity drift')
    check(build['allocator_env'].get('MALLOC_ARENA_MAX') == '16', 'allocator environment drift')
    check(build['xxhash_header_sha256'] == identity['xxhash']['sha256'], 'build hash-header mismatch')
    for name, digest in identity['sources'].items():
        if name.endswith(('.h', '.cpp')):
            check(build['source_sha256'].get(name) == digest, f'build/source linkage failed: {name}')

    references = manifest['budget_references']
    check(len(references) == 9, 'wrong budget provenance count')
    reference_pairs = set()
    for reference in references:
        dataset, seed = reference['dataset'], reference['seed']
        check((dataset, seed) not in reference_pairs, 'duplicate budget source')
        reference_pairs.add((dataset, seed))
        check(dataset in DATASETS and seed in SEEDS, 'unexpected budget source')
        path = sealed/'budget-references'/f'{dataset}-{seed}.json'
        match_hash(path, reference['sha256'])
        original = read(path)
        budget = PINNED_BUDGETS[dataset][SEEDS.index(seed)]
        expected = dict(entries=8000, mutations=1000, queries=100000, merge_every=250, block_entries=64,
                        max_key_bytes=4096, candidate_radius=2, lookups_per_update=9,
                        seed=seed, degree=3, dataset=dataset, method='certificate')
        check(reference['source_config'] == original['config'] == original['result']['config'] == expected,
              'budget source configuration mismatch')
        check(reference['field'] == 'result.memory.initial_requested_bytes'
              and reference['owned_byte_budget'] == original['result']['memory']['initial_requested_bytes'] == budget
              and original['result']['status'] == 'PASS', 'budget is not the original accepted allocation')
    return dict(manifest_sha256=sha256(packet/'manifest.json'), status_sha256=sha256(packet/'status.json'),
                summary_sha256=sha256(packet/'summary.json'), binary_sha256=identity['binary_sha256'],
                build_manifest_sha256=identity['build_manifest_sha256'],
                sealed_sources_verified=len(identity['sources']), budget_references_verified=9,
                scratch_directory_absent=True, scratch_identity=scratch)


def validate_io(io: dict, label: str) -> None:
    check(set(io) == set(IO_FIELDS), f'invalid I/O fields: {label}')
    for unit, value in io.items():
        count(value, f'{label}.{unit}')
    for operation in ('read', 'write'):
        operations, bytes_ = io[operation+'_ops'], io[operation+'_bytes']
        check(bytes_ % 4096 == 0, f'unaligned byte count: {label}')
        check((operations == 0) == (bytes_ == 0) and bytes_ <= operations*8192,
              f'{label}: counts differ from one/two-page transfers; interrupted attempts may add calls')


def validate_result(result: dict, config: dict) -> dict:
    check(result['status'] == 'PASS' and result['config'] == config, 'raw result/config mismatch')
    check(result['correctness'] == dict(false_positives=0, final_disk_validation='PASS', shared_mutation_io_identical=True),
          'correctness qualification failed')
    check(result['stable_first'] == (config['seed'] % 2 == 0), 'paired execution order changed')
    for field in ('source_trace_fnv1a64', 'query_trace_fnv1a64'):
        check(bool(re.fullmatch(r'[0-9a-f]{1,16}', result[field])), f'invalid {field}')
    n, updates, queries = config['entries'], config['mutations'], config['mutations']*9
    for method in ('direct', 'stable'):
        arm = result[method]
        check(arm['method'] == method and arm['queries'] == queries, 'method/query count mismatch')
        check(arm['owned_scratch_removed'] is True, 'owned arm file not removed')
        for field in ('queries', 'certified_queries', 'initial_certified', 'final_certified',
                      'admitted_insertions', 'rejected_insertions', 'models', 'disk_bytes'):
            count(arm[field], f'{method}.{field}')
        check(arm['certified_queries'] <= queries and arm['initial_certified'] <= n and arm['final_certified'] <= n,
              'certificate count exceeds population')
        near(arm['query_coverage'], arm['certified_queries']/queries, 'query coverage')
        near(arm['final_coverage'], arm['final_certified']/n, 'final coverage')
        check(0 <= arm['last_window_coverage'] <= 1, 'invalid final-window coverage')
        near(arm['last_window_coverage']*2250, round(arm['last_window_coverage']*2250), 'final-window integral count')
        seconds = arm['seconds']
        for field, value in seconds.items():
            check(isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value) and value >= 0,
                  f'invalid elapsed time: {method}.{field}')
        check(seconds['kernel'] > 0 and seconds['query'] > 0 and seconds['mutation'] > 0, 'nonpositive timed work')
        near(seconds['training_plus_kernel'], seconds['training']+seconds['kernel'], 'training-inclusive elapsed')
        check(seconds['kernel']+1e-8 >= seconds['query']+seconds['mutation'], 'subtimers exceed kernel elapsed')
        check(set(arm['io']) == set(PHASES), 'unexpected I/O phases')
        for phase in PHASES:
            validate_io(arm['io'][phase], f'{method}.{phase}')
        for unit in IO_FIELDS:
            check(arm['io']['training_plus_kernel'][unit] == sum(arm['io'][phase][unit] for phase in ('training', 'query', 'mutation')),
                  f'I/O phase sum mismatch: {method}.{unit}')
        setup, training, query, mutation = (arm['io'][phase] for phase in ('shared_setup', 'training', 'query', 'mutation'))
        check(setup['read_ops'] == setup['read_bytes'] == 0 and setup['write_ops'] >= n and setup['sync_ops'] >= 1,
              'initial file preparation count mismatch')
        check(mutation['write_ops'] >= updates and mutation['sync_ops'] >= updates and mutation['read_ops'] >= updates//2,
              'parent mutation work mismatch')
        check(query['write_ops'] == query['write_bytes'] == query['sync_ops'] == 0, 'query writes unexpectedly present')
        check(query['read_ops'] >= queries-arm['certified_queries'], 'fallback lacks a full-byte disk read')
        check(arm['disk_bytes'] % 4096 == 0 and setup['write_bytes'] <= arm['disk_bytes']
              <= setup['write_bytes']+updates//2*8192, 'final physical footprint mismatch')
        memory = arm['memory']
        for field, value in memory.items():
            if field != 'peak_model_bytes_per_entry':
                count(value, f'{method}.memory.{field}')
        near(memory['peak_model_bytes_per_entry'], memory['peak_model_bytes']/n, 'resident bytes/entry')
        if method == 'direct':
            check(not any(training.values()) and seconds['training'] == 0, 'direct control trained a model')
            check(arm['certified_queries'] == arm['initial_certified'] == arm['final_certified'] == arm['models']
                  == arm['admitted_insertions'] == arm['rejected_insertions'] == 0, 'direct control has model state')
            check(all(value == 0 for key, value in memory.items() if key != 'shared_router_bytes'),
                  'direct control contains accelerator memory')
        else:
            check(training['read_ops'] >= n and training['read_bytes'] == setup['write_bytes']
                  and training['write_ops'] == training['write_bytes'] == training['sync_ops'] == 0,
                  'initial source scan is missing or incorrectly charged')
            check(arm['admitted_insertions']+arm['rejected_insertions'] == updates//2, 'insertion admission totals mismatch')
            deleted_certificates = arm['initial_certified']+arm['admitted_insertions']-arm['final_certified']
            check(0 <= deleted_certificates <= updates//2, 'certificate lifecycle counts do not reconcile')
            for key in ('initial_model_bytes', 'final_model_bytes', 'peak_model_bytes',
                        'initial_model_usable_bytes', 'peak_model_usable_bytes'):
                check(memory[key] <= config['owned_byte_budget'], f'owned memory budget exceeded: {key}')
            check(memory['peak_model_usable_bytes'] >= memory['peak_model_bytes']
                  >= max(memory['initial_model_bytes'], memory['final_model_bytes']), 'resident high-water mismatch')
            check(memory['initial_model_usable_bytes'] >= memory['initial_model_bytes']
                  and memory['peak_model_usable_bytes'] >= memory['initial_model_usable_bytes'], 'allocator usable bytes mismatch')
            check(memory['lifetime_model_transient_peak_bytes'] >= memory['peak_model_bytes'], 'transient peak below resident')
            check(memory['build_peak_with_source_bytes'] >= memory['source_materialization_bytes']+memory['initial_model_bytes'],
                  'initial build peak omits source/model overlap')
            check(memory['source_scan_peak_upper_bound_bytes'] >= memory['source_materialization_bytes'], 'source scan peak omitted')
            check(memory['overall_accelerator_peak_upper_bound_bytes'] == max(memory[key] for key in
                  ('build_peak_with_source_bytes', 'lifetime_model_transient_peak_bytes', 'source_scan_peak_upper_bound_bytes')),
                  'overall accelerator peak does not reconcile')
            check(sum(memory[key] for key in ('occupancy_bytes', 'parameter_bytes', 'literal_bytes')) <= memory['final_model_bytes'],
                  'owned model components exceed total')
    direct, stable = result['direct'], result['stable']
    for phase in ('shared_setup', 'mutation'):
        check(direct['io'][phase] == stable['io'][phase], f'shared actual work differs: {phase}')
    check(direct['disk_bytes'] == stable['disk_bytes'] and
          direct['memory']['shared_router_bytes'] == stable['memory']['shared_router_bytes'], 'shared layout/router differs')
    for unit in ('read_ops', 'read_bytes'):
        check(stable['io']['query'][unit] <= direct['io']['query'][unit], 'certified fallback increased reads')
        if stable['certified_queries'] == 0:
            check(stable['io']['query'][unit] == direct['io']['query'][unit], 'zero coverage changed query I/O')
    expected_ratios = dict(
        training_plus_kernel_time_ratio=stable['seconds']['training_plus_kernel']/direct['seconds']['kernel'],
        training_plus_kernel_read_bytes_ratio=stable['io']['training_plus_kernel']['read_bytes']/direct['io']['training_plus_kernel']['read_bytes'],
        query_time_ratio=stable['seconds']['query']/direct['seconds']['query'])
    check(set(result['comparison']) == set(expected_ratios), 'unexpected comparison fields')
    for key, value in expected_ratios.items():
        near(result['comparison'][key], value, key)
    return expected_ratios


def metrics(result: dict) -> dict:
    direct, stable = result['direct'], result['stable']
    n, updates = result['config']['entries'], result['config']['mutations']
    out = dict(result['comparison'])
    out.update(resident_model_bytes_per_entry=stable['memory']['peak_model_bytes']/n,
               resident_model_usable_bytes_per_entry=stable['memory']['peak_model_usable_bytes']/n,
               final_model_bytes_per_entry=stable['memory']['final_model_bytes']/n,
               overall_accelerator_peak_upper_bound_bytes=stable['memory']['overall_accelerator_peak_upper_bound_bytes'],
               query_coverage=stable['query_coverage'], initial_coverage=stable['initial_certified']/n,
               final_coverage=stable['final_coverage'], final_window_coverage=stable['last_window_coverage'],
               insertion_admission_fraction=stable['admitted_insertions']/(updates/2), models=stable['models'],
               training_seconds=stable['seconds']['training'], training_read_ops=stable['io']['training']['read_ops'],
               training_read_bytes=stable['io']['training']['read_bytes'],
               direct_total_seconds=direct['seconds']['training_plus_kernel'],
               stable_total_seconds=stable['seconds']['training_plus_kernel'],
               direct_query_seconds=direct['seconds']['query'], stable_query_seconds=stable['seconds']['query'],
               direct_mutation_seconds=direct['seconds']['mutation'], stable_mutation_seconds=stable['seconds']['mutation'],
               direct_read_bytes=direct['io']['training_plus_kernel']['read_bytes'],
               stable_read_bytes=stable['io']['training_plus_kernel']['read_bytes'],
               read_bytes_saved=direct['io']['training_plus_kernel']['read_bytes']-stable['io']['training_plus_kernel']['read_bytes'],
               read_ops_ratio=stable['io']['training_plus_kernel']['read_ops']/direct['io']['training_plus_kernel']['read_ops'],
               shared_router_bytes=stable['memory']['shared_router_bytes'],
               shared_physical_file_bytes=stable['disk_bytes'],
               direct_shared_setup_seconds=direct['seconds']['shared_setup'],
               stable_shared_setup_seconds=stable['seconds']['shared_setup'])
    return out


def stats(values: list[float]) -> dict:
    return dict(count=len(values), median=statistics.median(values), min=min(values), max=max(values), values=values)


def analyze(packet: Path) -> dict:
    manifest, status, summary = (read(packet/name) for name in ('manifest.json', 'status.json', 'summary.json'))
    provenance = validate_provenance(packet, manifest, status, summary)
    sealed = packet/'sealed-inputs'
    records, groups, trace_pairs = [], defaultdict(list), defaultdict(list)
    receipts = {}
    for index, config in enumerate(manifest['matrix']):
        run_id = f"{index:03d}-{config['dataset']}-n8000-u{config['mutations']}-{config['profile']}-s{config['seed']}"
        directory = packet/run_id
        run_manifest, accepted, raw, usage = (read(directory/name) for name in
            ('manifest.json', 'accepted.json', 'result.json', 'resource-usage.json'))
        check(run_manifest['run_id'] == accepted['run_id'] == run_id, 'case identity mismatch')
        check(run_manifest['config'] == accepted['config'] == config, 'case configuration mismatch')
        check(accepted['result'] == raw and accepted['resource_usage'] == usage, 'accepted/raw receipt differs')
        check(usage['exit_code'] == 0, 'nonzero child exit')
        check(run_manifest['binary_sha256'] == manifest['identity']['binary_sha256'], 'case binary linkage failed')
        command = run_manifest['command']
        binary = str(sealed/'research_stable_generator_bench')
        check(command.count(binary) == 1, 'case command lacks unique sealed binary')
        arguments = command[command.index(binary)+1:]
        expected_arguments = []
        for key, value in config.items():
            expected_arguments.extend(('--'+key.replace('_', '-'), str(value)))
        # JSON key sorting can change dictionary order; validate a unique flag map.
        check(len(arguments) % 2 == 0 and len(set(arguments[::2])) == len(arguments)//2, 'duplicate/invalid harness flags')
        flags = dict(zip(arguments[::2], arguments[1::2]))
        expected_flags = dict(zip(expected_arguments[::2], expected_arguments[1::2]))
        expected_flags.update({'--queries': '100000', '--corpus': str(sealed/'data/public_suffix_list.dat'),
                               '--scratch-root': manifest['scratch']['path'], '--output': str(directory/'result.json')})
        check(flags == expected_flags, 'actual harness command differs from frozen contract')
        validate_result(raw, config)
        check(math.isfinite(accepted['elapsed_seconds']) and accepted['elapsed_seconds'] > 0, 'invalid case elapsed time')
        trace_pairs[(config['dataset'], config['seed'], config['mutations'])].append(raw)
        group = (config['dataset'], config['mutations'], config['profile'])
        record = dict(run_id=run_id, seed=config['seed'], owned_byte_budget=config['owned_byte_budget'],
                      source_trace_fnv1a64=raw['source_trace_fnv1a64'], query_trace_fnv1a64=raw['query_trace_fnv1a64'],
                      metrics=metrics(raw), process_resource_usage=usage,
                      total_cost_below_direct=raw['comparison']['training_plus_kernel_time_ratio'] < 1)
        records.append(record); groups[group].append(record)
        receipts[run_id] = {name: sha256(directory/name) for name in
                           ('manifest.json', 'accepted.json', 'result.json', 'resource-usage.json')}
    check(len(list(packet.glob('*/accepted.json'))) == 24, 'extra/missing accepted cases')
    check(len(trace_pairs) == 12, 'missing paired query-profile source traces')
    for pair in trace_pairs.values():
        check(len(pair) == 2 and {item['config']['profile'] for item in pair} == set(PROFILES), 'invalid profile pair')
        check(pair[0]['source_trace_fnv1a64'] == pair[1]['source_trace_fnv1a64'], 'source/mutation trace changed with profile')
        # Queries do not mutate the generator. This also catches accidental
        # query-driven learning or membership side effects in this candidate.
        for field in ('initial_certified', 'final_certified', 'admitted_insertions', 'rejected_insertions', 'models'):
            check(pair[0]['stable'][field] == pair[1]['stable'][field], f'query profile changed model state: {field}')
        for phase in ('shared_setup', 'training', 'mutation'):
            check(pair[0]['stable']['io'][phase] == pair[1]['stable']['io'][phase], f'profile changed nonquery work: {phase}')
    grouped = []
    check(len(groups) == len(summary['groups']) == 8, 'wrong group count')
    for (dataset, mutations, profile), members in sorted(groups.items()):
        members.sort(key=lambda row: row['seed'])
        check([row['seed'] for row in members] == list(SEEDS), 'group is missing a seed')
        runner_groups = [group for group in summary['groups'] if
                         (group['config']['dataset'], group['config']['mutations'], group['config']['profile'])
                         == (dataset, mutations, profile)]
        check(len(runner_groups) == 1, 'runner summary group mismatch')
        runner = runner_groups[0]
        check(set(runner['run_ids']) == {row['run_id'] for row in members} and set(runner['seeds']) == set(SEEDS),
              'runner summary has wrong group members')
        check(runner['budgets_by_seed'] == {str(row['seed']): row['owned_byte_budget'] for row in members},
              'runner summary budgets differ')
        grouped_metrics = {key: stats([row['metrics'][key] for row in members]) for key in members[0]['metrics']}
        for field in ('training_plus_kernel_time_ratio', 'training_plus_kernel_read_bytes_ratio', 'query_time_ratio'):
            recorded = runner['metrics']['harness.comparison.'+field]
            for statistic in ('median', 'min', 'max'):
                near(recorded[statistic], grouped_metrics[field][statistic], 'runner aggregate '+field+'.'+statistic)
        grouped.append(dict(dataset=dataset, mutations=mutations, profile=profile, seeds=list(SEEDS),
                            run_ids=[row['run_id'] for row in members], budgets_by_seed=runner['budgets_by_seed'],
                            cases_below_direct_total_cost=sum(row['total_cost_below_direct'] for row in members),
                            metrics=grouped_metrics))
    provenance['case_receipt_sha256'] = receipts
    return dict(schema='stable-generator-cost-analysis-v1', status='PASS',
                generated_utc=datetime.now(timezone.utc).isoformat(), packet=str(packet),
                analyzer=dict(path=str(Path(__file__).resolve()), sha256=sha256(Path(__file__))),
                verified_cases=24, paired_arms=48, groups=grouped, cases=records, provenance=provenance,
                interpretation={
                    'ratio': 'Below1 means the stable arm used less elapsed time/read bytes for the same trace. Ratios are computed per seed before aggregation.',
                    'charged_work': 'Initial cold source scan and fitting, training-source release, all FK probes/fallbacks, synchronous parent mutations, and model updates. Shared file preparation, validation and cleanup are outside the comparison.',
                    'memory': 'Resident requested and allocator usable model bytes obey the pinned budget. Source/build/update transient peaks are separately charged and may exceed that resident budget. Shared disk routing memory is reported for both arms.',
                    'physical_io': 'Issued O_DIRECT calls/bytes on a standalone one-record-per4/8KiB-extent store. OS data-cache bypass is not a guarantee of NAND-cold reads, nor native Axiom layout or FK throughput.',
                    'coverage': 'Query-weighted exact-positive coverage; UNKNOWN falls through. Initial/final and last250-mutation coverage are separate. No repeated retraining or growing model layers.',
                    'datasets': 'The nonlinear positive control has four shared byte templates of lengths16/64/256/4096, with an8-byte quadratic numeric field. The learner receives the actual strings, not that formula. This is strong structured-data evidence; PSL and random-byte controls determine the demonstrated limits for other content.',
                    'statistics': 'Three-seed medians and ranges are descriptive, not confidence intervals or a significance test. Paired-process CPU/RSS include both arms, preparation and validation.',
                    'break_even': 'No query-count break-even is extrapolated from mixed elapsed time: changing query frequency can change device-cache behavior and the relative fixed/variable costs. Actual measured ratios are retained.'})


def markdown(analysis: dict) -> str:
    lines = ['Standalone stable-generator cold-read cost,24 paired cases. Training and mutations are charged.', '',
             '| Dataset | Mutations | Queries | Total time ratio,median[min,max] | Read-byte ratio | Query time ratio | Resident B/entry | Query coverage | Training seconds |',
             '|---|---:|---|---:|---:|---:|---:|---:|---:|']
    for group in analysis['groups']:
        metric = group['metrics']; total = metric['training_plus_kernel_time_ratio']
        lines.append(f"| {group['dataset']} | {group['mutations']} | {group['profile']} | "
                     f"{total['median']:.4f}[{total['min']:.4f},{total['max']:.4f}] | "
                     f"{metric['training_plus_kernel_read_bytes_ratio']['median']:.4f} | "
                     f"{metric['query_time_ratio']['median']:.4f} | "
                     f"{metric['resident_model_bytes_per_entry']['median']:.3f} | "
                     f"{100*metric['query_coverage']['median']:.2f}% | {metric['training_seconds']['median']:.6f} |")
    lines += ['', 'Ratios below1 favor the stable model. All per-seed values and ranges are in the JSON analysis.', '',
              analysis['interpretation']['charged_work'], '', analysis['interpretation']['memory'], '',
              analysis['interpretation']['physical_io'], '', analysis['interpretation']['statistics'], '']
    return '\n'.join(lines)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', required=True, type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--markdown', type=Path)
    arguments = parser.parse_args()
    packet = arguments.packet.resolve(strict=True)
    result = analyze(packet)
    output = arguments.output or packet/'analysis.json'
    output.write_text(json.dumps(result, indent=2, sort_keys=True, allow_nan=False)+'\n')
    if arguments.markdown:
        arguments.markdown.write_text(markdown(result))
    print(json.dumps(dict(status='PASS', cases=24, groups=8, output=str(output))))


if __name__ == '__main__':
    main()
