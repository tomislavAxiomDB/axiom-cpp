import json,re
import verify_memtable_capacity_v30_cache as verify_rolling_pressure_cache

def validate_runtime(letter, packet, metrics):
    """Check sharing activation, available charged-memory counters and errors."""
    text = (packet / 'run.log').read_text()
    assert metrics['effective_configuration'] == json.loads((packet/'plan.json').read_text())['expected_configuration']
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
    assert budget == 716308480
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
    sampled = verify_rolling_pressure_cache.verify(packet)
    return dict(state='PASS', sampled_memory=sampled, wal_disabled=True, wal_sync=metrics['axiom-wal-sync'], wal_io=wal_io, sharing_enabled=True, sharing_exercised=peak > 0,
                configuration=config, memory=memory, foreground_cache=cache,
                coverage='Constructor configuration, foreground counters, terminal budget counters and the same September invariants at the user-authorized capacity over 250 ms memory samples.')
