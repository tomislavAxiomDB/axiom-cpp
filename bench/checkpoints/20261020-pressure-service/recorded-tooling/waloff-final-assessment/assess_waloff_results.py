#!/usr/bin/env python3
"""Compare requested WAL-off measurements with retained WAL-on controls, preserving D failure and v17 provenance."""
import datetime
import json
from pathlib import Path
import re
import shutil
import waloff_v17_common as common

R = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')


def latency(data):
    return {op: {key: float(value) for key, value in re.findall(r'([\w.]+)=([0-9.]+)', fields)}
            for op, fields in re.findall(r'\[([A-Z-]+): ([^\]]+)\]', data['final_latency_line'])}


def difference(now, before):
    return 100 * (now / before - 1) if before else None


def fields(lines, prefix):
    return [dict(re.findall(r'([\w-]+)=([^ ]+)', line)) for line in lines if line.startswith(prefix)]


def assess(letter):
    version = 'waloff-' + letter + ('-v17' if letter in 'ef' else '-v16')
    data = common.read(f'kv-{version}-summary.json')
    old = common.read(f'kv-sharing-{letter}-v16-summary.json')
    if letter == 'd':
        assert common.read('completion-kv-waloff-d-v16.json')['state'] == 'FAILED'
        assert common.read('kv-waloff-d-v16-reopen/status.json')['state'] == 'FAILED'
        archive = common.read('waloff-d-v17-recovery-archive.json')
        reopen = common.read('kv-waloff-d-v17-recovery/status.json')
    else:
        archive = common.read(f'kv-{version}-archive.json')
        reopen = common.read(f'kv-{version}-reopen/status.json')
        assert common.read(f'completion-kv-{version}.json')['state'] == letter.upper() + '_VALIDATED_AND_ARCHIVED'
    assert archive['state'] == 'VERIFIED' and reopen['state'] == 'PASS'
    assert common.digest(archive['archive']) == archive['sha256']
    assert data['exit_status'] == 0 and not data['errors']
    assert data['effective_configuration'] == common.waloff_config(old['effective_configuration'])
    assert data['source_manifest_sha256'] == common.digest(R / ('source-v17-manifest.json' if letter in 'ef' else 'source-v16-manifest.json'))
    assert old['source_manifest_sha256'] == common.digest(R / 'source-v16-manifest.json')
    assert data['phases']['load']['operations'] == old['phases']['load']['operations'] == 1000000000
    assert data['phases']['run']['operations'] == old['phases']['run']['operations'] == common.operations(letter)
    packet = Path(data['packet'])
    sharing = common.validate_runtime(letter, packet, data)
    assert sharing == data['sharing_validation']
    lines = (packet / 'run.log').read_text().splitlines()
    profiles = fields(lines, '[tiering] in-band-route profile')
    complete = [p for p in profiles if all(key in p for key in ('total-route-peak-bytes', 'transient-limit-bytes'))]
    assert complete
    for row in complete:
        assert int(row['total-route-peak-bytes']) <= int(row['transient-limit-bytes']), row
    shutdown = [line for line in lines if line.startswith('[shutdown] joined ')]
    assert shutdown and all('io-errno=0' in line for line in shutdown)
    routing = data.get('axiom-routing-memory')
    fpr_data = data.get('axiom-routing-fpr')
    if routing:
        assert routing['physical_accounting_valid'] == '1'
        assert routing['duplicate_entries'] == routing['migration_walk_flips'] == '0'
    else:
        assert '[axiom-routing-final] state=rollback-requires-reopen metrics_suppressed=1 durable_sources_retained=1' in lines
        assert fpr_data is None
        assert any('routing-requires-reopen=1' in line for line in shutdown)
    counts = data.get('logical_operation_counts', data['operation_counts'])
    assert sum(counts.values()) == common.operations(letter)
    current_latency, previous_latency = latency(data), latency(old)
    run, baseline_run = data['phases']['run'], old['phases']['run']
    inclusive_rate = run['operations'] / (run['seconds'] + run['cleanup_seconds'])
    previous_inclusive_rate = baseline_run['operations'] / (baseline_run['seconds'] + baseline_run['cleanup_seconds'])
    fpr = float(fpr_data['query_fpr']) if fpr_data else None
    old_lines = (Path(old['packet']) / 'run.log').read_text().splitlines()
    old_cache = fields(old_lines, '[axiom-cache] phase=foreground ')
    additional_observation = None
    observer_path = R / 'rss-diagnostics/f-v17-observer-status.json'
    if letter == 'f' and observer_path.exists():
        observer = json.loads(observer_path.read_text())
        additional_observation = {key: observer.get(key) for key in ('state', 'started_utc', 'finished_utc', 'method', 'captures', 'failed_captures', 'capture_total_us')}
        additional_observation['scope'] = 'Only F WAL OFF received this extra external read-only observer, starting after load. Capture time is observer wall time, not an estimated benchmark slowdown.'
    return dict(workload=letter.upper(), state='MEASURED_V16_REOPEN_FAILED_V17_RECOVERY_PASSED' if letter == 'd' else 'COMPLETE_VALIDATED_ARCHIVED',
                measured_engine_version='v17' if letter in 'ef' else 'v16', control_engine_version='v16',
                original_reopen_status='FAILED' if letter == 'd' else 'PASS',
                packet=str(packet), control_packet=old['packet'],
                load=data['phases']['load'], run=run, control_phases=old['phases'],
                load_run_cleanup_seconds=data['phases']['load']['seconds'] + run['seconds'] + run['cleanup_seconds'],
                run_including_cleanup_ops_s=inclusive_rate,
                peak_rss_kib=data['peak_rss_kib'], control_peak_rss_kib=old['peak_rss_kib'],
                logical_operation_counts=counts, latency_us=current_latency, control_latency_us=previous_latency,
                latency_scope=data.get('latency_scope', 'Per-operation database calls; F has no end-to-end RMW histogram.' if letter == 'f' else 'Per-operation database calls.'),
                percentage_changes=dict(load_ops_s=difference(data['phases']['load']['ops_s'], old['phases']['load']['ops_s']),
                    run_ops_s=difference(run['ops_s'], baseline_run['ops_s']),
                    run_including_cleanup_ops_s=difference(inclusive_rate, previous_inclusive_rate),
                    peak_rss_kib=difference(data['peak_rss_kib'], old['peak_rss_kib']),
                    latency={op: {key: difference(value, previous_latency[op][key]) for key, value in values.items() if key != 'Count'} for op, values in current_latency.items()}),
                sharing_validation=sharing, control_foreground_cache=old_cache,
                routing=routing, control_routing=old.get('axiom-routing-memory'),
                routing_fpr=fpr, control_routing_fpr=old.get('axiom-routing-fpr'),
                configured_fpr_target=0.05, fpr_target_exceeded=fpr > .05 if fpr is not None else None,
                routing_quality_fully_assessed=bool(routing and fpr_data),
                routing_precision_levels=fields(lines, '[axiom-routing-level]'),
                routing_memory_profiles_checked=len(complete), incomplete_profile_lines=len(profiles) - len(complete),
                final_runs_per_tier=data['axiom-tiers']['runs_per_tier'], scan=data['axiom-scan'],
                reopen_status=reopen['state'], reopen_and_check_seconds=(datetime.datetime.fromisoformat(reopen['finished_utc']) - datetime.datetime.fromisoformat(reopen['started_utc'])).total_seconds(),
                reopen_timing_scope='Entire reopen + 10000-read validation process, including close.',
                additional_memory_observation=additional_observation,
                archive={key: archive[key] for key in ('archive', 'sha256', 'bytes', 'catalog_sha256')},
                comparison_scope=('v17 compaction ownership fix and WAL OFF versus retained v16 WAL ON; throughput difference is not solely attributable to WAL. ' if letter in 'ef' else 'Same v16 executable; WAL OFF versus ON. ') + ('Original D reopen FAILED, corrected v17 recovered same database and closed normally. ' if letter == 'd' else '') + 'Same scale and all other settings; sharing ON. Independent random request streams and compaction topology; single runs, not repeated paired traces.')


if __name__ == '__main__':
    common.check_plan()
    original = common.read('waloff-v16-status.json')
    resumed = common.read('waloff-v17-status.json')
    assert original['state'] == 'FAILED' and original['completed'] == ['A', 'B']
    available = ['A', 'B', 'D'] + resumed['completed']
    report = dict(state='MEASUREMENTS_COMPLETE_WITH_ORIGINAL_D_FAILURE' if resumed['completed'] == ['E', 'F'] else 'PARTIAL',
        recorded_utc=common.utc(), original_controller=original['state'], resumption_controller=resumed['state'],
        order=list('ABDEF'), measured_and_archived=available,
        configuration_changes={'axiom.disable_wal': [False, True]}, sharing_enabled=True,
        engine_versions={'A':'v16','B':'v16','D':'v16 measured; original reopen failed; corrected v17 recovery passed','E':'v17','F':'v17'},
        retained_readonly_workload='C: completed sharing-on WAL-on result, not a WAL-off measurement',
        results={letter:assess(letter.lower()) for letter in available})
    target = R / 'assessment-waloff-results.json'
    target.write_text(json.dumps(report,indent=2)+'\n')
    for directory in (common.P,W): shutil.copy2(target,directory/target.name)
    print(json.dumps(dict(state=report['state'],completed=available,results={letter:{'ops_s':row['run']['ops_s'],'change_percent':row['percentage_changes']['run_ops_s'],'fpr':row['routing_fpr'],'state':row['state']} for letter,row in report['results'].items()})))
