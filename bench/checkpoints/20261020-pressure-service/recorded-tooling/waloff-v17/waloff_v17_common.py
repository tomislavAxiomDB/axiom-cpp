#!/usr/bin/env python3
"""Checks for the remaining WAL-off E/F runs with the validated compaction ownership fix."""
import datetime
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import pwd
import re
import shlex
import subprocess

R = Path(__file__).resolve().parent
ORDER = list('ef')
P = Path('/home/ubuntu/axiom-pressure-service-results.20261020')


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def read(name):
    return json.loads((R / name).read_text())


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def load(name):
    spec = importlib.util.spec_from_file_location(name, R / (name + '.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def operations(letter):
    return 30000000 if letter == 'e' else 1000000000


def check_plan():
    plan = read('waloff-v17-plan.json')
    assert read('validation-v17.json')['state'] == 'PASS'
    for kind, expected in [('baseline-v2', 'REPRODUCED'), ('candidate-v2', 'PASS'), ('candidate-asan-v2', 'PASS')]:
        assert read('journal-handoff-regression/' + kind + '-status.json')['state'] == expected
    assert read('kv-waloff-d-v17-recovery/status.json')['state'] == 'PASS'
    assert plan['order'] == ORDER and plan['records'] == 1000000000
    assert plan['source_manifest_sha256'] == digest(R / 'source-v17-manifest.json')
    assert plan['binary_sha256'] == digest(R / 'ycsb-v17/ycsb')
    for name, expected in plan['tools'].items():
        assert digest(R / name) == expected, name
    for name, expected in plan['control_summaries'].items():
        assert digest(R / name) == expected, name
    return plan


def check_predecessor(letter, check_catalog=False):
    assert letter in ORDER
    check_plan()
    if letter == 'e':
        predecessor = 'waloff-d-v16'
        previous_letter = 'd'
        assert read('waloff-v16-status.json')['state'] == 'FAILED'
        assert read('completion-kv-waloff-d-v16.json')['state'] == 'FAILED'
        assert read('kv-waloff-d-v16-reopen/status.json')['state'] == 'FAILED'
        assert read('kv-waloff-d-v17-recovery/status.json')['state'] == 'PASS'
        archive = read('waloff-d-v17-recovery-archive.json')
        assert archive['original_reopen'] == 'FAILED' and archive['corrected_recovery'] == 'PASS'
        preserved = read('kv-waloff-d-v17-recovered-pool-evidence/receipt.json')
    else:
        predecessor = 'waloff-e-v17'
        previous_letter = 'e'
        assert read(f'completion-kv-{predecessor}.json')['state'] == 'E_VALIDATED_AND_ARCHIVED'
        assert read(f'kv-{predecessor}-reopen/status.json')['state'] == 'PASS'
        archive = read(f'kv-{predecessor}-archive.json')
        preserved = read(f'kv-{predecessor}-pool-evidence/receipt.json')
    summary = read(f'kv-{predecessor}-summary.json')
    assert summary['exit_status'] == 0 and not summary['errors']
    assert summary['phases']['load']['operations'] == 1000000000
    assert summary['phases']['run']['operations'] == operations(previous_letter)
    assert archive['state'] == 'VERIFIED' and preserved['state'] == 'PRESERVED'
    assert digest(archive['archive']) == archive['sha256']
    assert archive['catalog_sha256'] == preserved['catalog_sha256']
    packet = Path(summary['packet'])
    status = dict(line.split('=', 1) for line in (packet / 'tracked-service.status').read_text().splitlines() if '=' in line)
    assert status['state'] == 'EXITED' and status['exit'] == '0'
    systemctl = ['systemctl', '--user', 'show', status['unit'], '-p', 'ActiveState', '--value']
    if os.geteuid() == 0:
        systemctl = ['sudo', '-n', '-u', 'ubuntu', 'env', 'XDG_RUNTIME_DIR=/run/user/' + str(pwd.getpwnam('ubuntu').pw_uid), *systemctl]
    assert subprocess.check_output(systemctl, text=True).strip() == 'inactive'
    identity = json.loads((packet / 'native-identity.json').read_text())
    proc = Path('/proc') / str(identity['native_pid'])
    assert not proc.exists() or (proc / 'stat').read_text().rsplit(')', 1)[1].split()[19] != identity['native_start_ticks']
    if check_catalog:
        whole = load('whole_pool_image')
        whole.preflight()
        _, nodes, _ = whole.p.catalog()
        assert whole.catalog_digest(nodes) == preserved['catalog_sha256'], 'predecessor pool changed'
    return dict(workload=previous_letter.upper(), version=predecessor,
                archive=archive['archive'], archive_sha256=archive['sha256'],
                catalog_sha256=preserved['catalog_sha256'])


def preflight(letter, binary, packet, properties):
    check_plan()
    packet.mkdir(parents=True, exist_ok=True)
    baseline = Path(read(f'preparation-sharing-{letter}-v16.json')['kv']['result_dir'])
    old = json.loads((baseline / 'config-preflight.json').read_text())
    assert digest(binary) == read('waloff-v17-plan.json')['binary_sha256']
    assert digest(properties) == old['properties_sha256'], 'properties drift'
    argv = shlex.split((baseline / 'command.txt').read_text())
    assert argv == old['argv']
    assert argv.count('axiom.page_cache_share_pipeline=true') == 1
    assert not any(a.startswith('axiom.disable_wal=') for a in argv)
    argv[0] = str(binary)
    argv[argv.index('-P') + 1] = str(properties)
    argv = ['axiom.dbpath=' + str(packet / 'logical-db') if a.startswith('axiom.dbpath=') else a for a in argv]
    i = argv.index('axiom.page_cache_share_pipeline=true') + 1
    argv[i:i] = ['-p', 'axiom.disable_wal=true']
    assert f'operationcount={operations(letter)}' in argv and 'recordcount=1000000000' in argv
    environment = dict(os.environ, TZ='UTC', LC_ALL='C')
    for key in list(environment):
        if key.startswith('AXIOM_') or key in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX'):
            del environment[key]
    environment.update(old['environment'])
    assert subprocess.check_output(['stat', '-c', '%U:%G %a', '/dev/nvme2n1'], text=True).strip() == 'root:disk 660'
    with (packet / 'config-preflight.log').open('w') as log:
        result = subprocess.run(['gdb', '--batch', '--nx', '-x', str(R / 'preflight-waloff-constructor-v17.gdb'), '--args', *argv],
                                env=environment, cwd=packet, stdout=log, stderr=subprocess.STDOUT, timeout=60)
    text = (packet / 'config-preflight.log').read_text()
    assert result.returncode == 0, text[-3000:]
    assert 'CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION' in text
    assert 'CONFIG_PREFLIGHT_SHARING_ENABLED floor_bytes=65536 pipeline_bytes=637534208' in text
    observed = [line for line in text.splitlines() if line.startswith('AXIOM_CONFIG ')]
    expected = waloff_config(old['effective_configuration'])
    assert 'CONFIG_PREFLIGHT_WAL_DISABLED' in text
    assert observed == [expected], (observed, expected)
    receipt = dict(state='PASS', binary=str(binary), binary_sha256=digest(binary), argv=argv,
                   environment=old['environment'], properties_sha256=digest(properties), baseline=str(baseline),
                   effective_configuration=observed[0], page_cache_share_pipeline=True,
                   wal_disabled=True, authorized_configuration_changes={'axiom.disable_wal': [False, True]})
    (packet / 'config-preflight.json').write_text(json.dumps(receipt, indent=2) + '\n')
    return receipt


def validate_runtime(letter, packet, metrics):
    """Check sharing activation, available charged-memory counters and errors."""
    text = (packet / 'run.log').read_text()
    assert metrics['effective_configuration'] == waloff_config(read(f'kv-sharing-{letter}-v16-summary.json')['effective_configuration'])
    configs = re.findall(r'^\[config\] page_cache_share_pipeline=1 (.+)$', text, re.M)
    assert len(configs) == 1, configs
    config = dict(re.findall(r'([\w-]+)=([^ ]+)', configs[0]))
    assert config['floor_bytes'] == '65536' and config['idle_tail_policy'] == 'drain'
    def fields(prefix):
        rows = [dict(re.findall(r'([\w-]+)=([^ ]+)', line)) for line in text.splitlines() if line.startswith(prefix)]
        assert len(rows) == 1, (prefix, rows)
        return rows[0]
    memory = fields('[axiom-memory] ')
    cache = fields('[axiom-cache] phase=foreground ')
    budget = int(memory['pipeline_budget_bytes'])
    assert budget == 637534208
    assert int(memory['resident_pipeline_budget_bytes']) == budget
    assert 0 <= int(memory['reserved_bytes_peak']) <= budget
    assert 0 <= int(memory['cache_peak_reserved_bytes']) <= budget
    for key in ('reserved_bytes_now', 'cache_reserved_bytes', 'live_reservations_now', 'compaction_workspace_reserved_bytes', 'compaction_workspace_live_reservations'):
        assert memory[key] == '0', (key, memory[key])
    charge, peak = int(cache['elastic_bytes']), int(cache['elastic_peak_bytes'])
    slab = int(config['elastic_slab_bytes'])
    assert int(cache['floor_bytes']) == 65536
    assert 0 <= charge <= peak <= int(memory['cache_peak_reserved_bytes']) <= budget
    assert charge % slab == 0 and peak % slab == 0
    assert int(cache['elastic_control_bytes']) == int(config['elastic_control_bytes'])
    assert int(cache['slots']) == 16 + charge // slab * 256
    assert 0 <= int(cache['resident']) <= int(cache['slots'])
    assert (int(cache['elastic_grows']) - int(cache['elastic_shrinks'])) * slab == charge
    failures = re.findall(r'\[([A-Z-]+(?:-|_)FAILED): Count=(\d+)', text)
    assert all(int(count) == 0 for _, count in failures), failures
    assert all(int(v) == 0 for v in metrics['axiom-wal-sync'].values()), metrics['axiom-wal-sync']
    assert '[axiom-wal-write-pipeline]' not in text
    wal_io = [dict(re.findall(r'([\w-]+)=([^ ]+)', line)) for line in text.splitlines()
              if line.startswith('[axiom-io-foreground] class=wal-')]
    assert {row['class'] for row in wal_io} == {'wal-wr', 'wal-fsync'}, wal_io
    assert all(row['ops'] == row['bytes'] == '0' for row in wal_io), wal_io
    assert all(metrics['axiom-scan'][key] == '0' for key in ('scan_errors', 'db_errors', 'decode_errors'))
    return dict(state='PASS', wal_disabled=True, wal_sync=metrics['axiom-wal-sync'], wal_io=wal_io, sharing_enabled=True, sharing_exercised=peak > 0,
                configuration=config, memory=memory, foreground_cache=cache,
                coverage='Constructor configuration, foreground charged-cache counters, terminal budget counters; unchanged memory_sample_ms=0 supplies no continuous joint-budget samples.')


def waloff_config(configuration):
    assert configuration.startswith('AXIOM_CONFIG wal=enabled '), configuration
    return configuration.replace('AXIOM_CONFIG wal=enabled ', 'AXIOM_CONFIG wal=disabled ', 1)
