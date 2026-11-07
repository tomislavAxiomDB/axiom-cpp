"""Extra preflight for a qualified scan candidate and an explicit historical control."""
import importlib.util
import json
from pathlib import Path

from run_range_move_verified import digest, require

def verify_group(plan):
    source = Path(plan['group_source_root'])
    manifest = Path(plan['group_source_manifest'])
    expected = json.loads(manifest.read_text())
    require({str(p.relative_to(source)): digest(p) for p in source.rglob('*') if p.is_file()} == expected,
            'frozen scan source changed')
    qualification = json.loads(Path(plan['group_qualification']).read_text())
    require(qualification['state'] == 'PASS' and qualification['source'] == str(source) and
            qualification['manifest_sha256'] == digest(manifest), 'scan qualification differs')
    expected_tests = set(['scan_buffer_fill', 'scan_session', 'database_scan', 'database_scan_small_cache', 'database_scan_cached_descriptor', 'database_scan_bounds', 'database_scan_feedback', 'database_scan_limit', 'database_scan_coverage', 'database_scan_compacted_deletion_coverage', 'database_seal_scan_coverage', 'database_scan_unpublished_gap', 'database_scan_gap_continuation', 'database_snapshots', 'database_snapshots_streaming', 'database_range_delete', 'database_range_delete_coalesced', 'scan_empty_owner_release', 'scan_empty_owner_release_streaming', 'page_checksums', 'uring_partial_submit', 'uring_partial_submit_sqpoll', 'uring_completion_retry', 'uring_completion_retry_sqpoll', 'uring_eintr', 'uring_group_completion', 'uring_group_completion_fallback', 'uring_overlap', 'uring_overlap_fallback', 'ingest_generation_progress', 'recovered_l0_cohorts', 'range_export'])
    require(set(qualification['evidence']) == {'release', 'asan', 'tsan'},
            'scan qualification modes differ')
    for mode, evidence in qualification['evidence'].items():
        path = Path(evidence['path'])
        require(digest(path) == evidence['sha256'], 'scan qualification receipt changed')
        receipt = json.loads(path.read_text())
        require(receipt['state'] == receipt['final_input_seals'] == 'PASS' and
                receipt['source'] == str(source) and
                set(receipt['tests_passed']) == expected_tests and
                len(receipt['tests_passed']) == len(expected_tests),
                'scan qualification incomplete: ' + mode)
    negative = qualification['negative_control']
    require(digest(Path(negative['path'])) == negative['sha256'], 'negative control changed')
    negative_result = json.loads(Path(negative['path']).read_text())
    require(negative_result['state'] == 'PASS' and negative_result['exit_code'] == 1 and
            negative_result['test_sha256'] == digest(source / 'tests/test_scan_buffer_fill.cpp'), 'negative control failed')
    bounded = qualification['bounded_negative_control']
    require(digest(Path(bounded['path'])) == bounded['sha256'], 'bounded negative control changed')
    bounded_result = json.loads(Path(bounded['path']).read_text())
    require(bounded_result['state'] == 'PASS' and bounded_result['exit_code'] == 1 and
            bounded_result['test_sha256'] == digest(source / 'tests/test_scan_buffer_fill.cpp'),
            'bounded scan path was not checked against the rejected candidate')
    ae = Path(plan['prerequisite_ae'])
    require(json.loads((ae / 'assessment-v1.json').read_text())['proceed_to_raw_validation'] is True, 'A/E performance acceptance pending')
    state = json.loads((ae / 'sequence-status.json').read_text())
    require(state['state'] == 'PASS' and state['source'] == str(source), 'A/E prerequisite incomplete or different')
    for role in ('e1b', 'a1b'):
        summary = json.loads((ae / role / 'summary.json').read_text())
        require(all(summary[k] == 'PASS' for k in ('state', 'cleanup', 'permission_restore', 'reopen')) and
                not summary['errors'] and summary['configuration_matches_baseline'], 'A/E prerequisite failed')
    for role in ('control', 'candidate'):
        binary = plan['binaries'][role]
        require(digest(Path(binary['path'])) == binary['sha256'], 'comparison binary changed')

def verify_reused_control(plan, args, environment):
    spec = plan['reused_control']
    require(not args.fixture and args.keys == spec['keys'] == 1000000000,
            'historical control is valid only for its exact representative scale')
    packet = Path(spec['packet'])
    require(packet.is_absolute() and packet == packet.resolve(), 'historical control must be canonical')
    files = {str(p.relative_to(packet)) for p in packet.rglob('*') if p.is_file()}
    require(files == set(spec['files_sha256']), 'historical control file set changed')
    for relative, expected in spec['files_sha256'].items():
        require(digest(packet / relative) == expected, 'historical control evidence changed: ' + relative)
    pair = packet.parent
    state = json.loads((pair / 'status.json').read_text())
    require(state['state'] == 'PASS' and state['fixture'] is False and
            state['keys'] == args.keys and state['writer_operations'] == args.keys // 2,
            'historical control incomplete or work differs')
    previous_plan = Path(state['plan'])
    require(digest(previous_plan) == state['plan_sha256'], 'historical control plan changed')
    old_plan = json.loads(previous_plan.read_text())
    require(plan['binaries']['control'] == old_plan['binaries'][packet.name], 'historical control binary differs')
    reader_spec = importlib.util.spec_from_file_location('raw_comparison_evidence', plan['raw_comparison_reader'])
    reader = importlib.util.module_from_spec(reader_spec); reader_spec.loader.exec_module(reader)
    validated = reader.load_arm(pair, packet.name, state, old_plan)
    require(reader.normalized_profile(validated['profile']) == plan['representative_profile'],
            'historical control effective profile differs')
    require(validated['invocation']['environment'] == environment, 'historical control environment differs')
    invocation = validated['invocation']['argv']
    expected_argv = [plan['binaries']['control']['path'], '--live-destination', '--db-root', '<db>',
                     '--report-root', '<report>', '--keys', str(args.keys), '--value-bytes', '100',
                     '--writer-key-window', str(args.keys), '--batch-size', '1000', '--writers', '1',
                     '--warmup-timeout-seconds', str(args.warmup_timeout_seconds),
                     '--writer-operations', str(args.keys // 2), '--finish-maintenance', '1',
                     '--raw-device', args.raw_device]
    require(reader.normalized_argv({'argv': invocation}) == reader.normalized_argv({'argv': expected_argv}),
            'historical control invocation differs')
    for reset in validated['raw_resets'].values():
        require(reset['receipt']['formatter_manifest'] == str(args.formatter_manifest),
                'historical control formatter differs')
    identity = json.loads((packet / 'native-identity.json').read_text())
    proc = Path('/proc') / str(identity['pid']) / 'stat'
    if proc.exists():
        require(int(proc.read_text().rsplit(') ', 1)[1].split()[19]) != identity['start_ticks'],
                'historical control process is still present')
    return json.loads((packet / 'native-result.json').read_text())
