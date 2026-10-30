"""Explicit InnoDB mapping of existing budgets and recorded native policies."""
import json
import math
from pathlib import Path


def from_controls(kv_path, myrocks_settings, comparison_path, allocator):
    kv = json.loads(Path(kv_path).read_text())['engines']['rocksdb']
    native = json.loads(Path(myrocks_settings).read_text())['variables']
    measured = json.loads(Path(comparison_path).read_text())['engines']['myrocks']['measurement_resources']
    aggregate = kv['write_buffer_bytes'] * kv['max_write_buffers']
    page = int(native['innodb_page_size'])
    # A documented device-rate starting point, not a claimed optimum: map
    # observed NVMe1 host write bandwidth to native page-sized I/O. Keep its
    # provenance in the profile; never bake this measured capacity into code.
    capacity = math.ceil(measured['device_io_host_wide']['nvme1n1']['write_bytes'] /
                         measured['covered_seconds'] / page)
    changes = {'innodb_buffer_pool_size': str(aggregate),
               'innodb_log_file_size': str(aggregate),
               'innodb_flush_neighbors': '0',
               'innodb_io_capacity': str(capacity),
               'innodb_io_capacity_max': str(2 * capacity)}
    preserved = ('innodb_log_buffer_size', 'innodb_read_io_threads', 'innodb_write_io_threads',
                 'innodb_purge_threads', 'innodb_use_native_aio', 'innodb_linux_aio',
                 'innodb_adaptive_flushing', 'innodb_flush_sync', 'innodb_adaptive_hash_index',
                 'innodb_doublewrite', 'innodb_checksum_algorithm', 'innodb_page_size',
                 'innodb_data_file_buffering', 'innodb_log_file_buffering',
                 'innodb_data_file_write_through', 'innodb_log_file_write_through',
                 'innodb_flush_log_at_trx_commit', 'innodb_flush_method', 'innodb_file_per_table',
                 'innodb_force_recovery', 'innodb_read_only', 'innodb_fast_shutdown', 'innodb_snapshot_isolation',
                 'innodb_buffer_pool_dump_at_shutdown', 'innodb_buffer_pool_load_at_startup',
                 'log_bin', 'thread_handling', 'max_connections', 'tx_isolation')
    expected = {key: native[key] for key in preserved}
    expected.update(changes)
    assert expected['innodb_flush_log_at_trx_commit'] == '1'
    assert expected['innodb_doublewrite'] == 'ON' and expected['innodb_checksum_algorithm'] == 'full_crc32'
    assert expected['tx_isolation'] == 'REPEATABLE-READ'
    return {'profile': 'innodb-kv-resource-mapping-v1',
            'baseline': str(Path(kv_path).resolve()),
            'native_defaults': str(Path(myrocks_settings).resolve()),
            'io_reference': str(Path(comparison_path).resolve()),
            'options': [f'--{k.replace("_", "-")}={v}' for k,v in changes.items()],
            'expected_variables': expected,
            'server_environment': {'LD_PRELOAD': str(Path(allocator).resolve())},
            'load_buffer_bytes': kv['write_buffer_bytes'],
            'io_capacity_derivation': {'observed_write_bytes': measured['device_io_host_wide']['nvme1n1']['write_bytes'],
                                       'covered_seconds': measured['covered_seconds'], 'page_bytes': page,
                                       'pages_per_second_ceiling': capacity, 'emergency_multiplier': 2},
            'limits': ['1 GiB page pool and disk redo capacity are analogous budgets, not memtables.',
                       'Native workers, allocator, page format, log buffer, durability and doublewrite are preserved.',
                       'NVMe flushing starts from recorded host write bandwidth; this is not a saturation result.',
                       'Whole-service memory is measured with the same unlimited allowance as MyRocks.']}


def verify(profile, settings):
    assert profile['profile'] == 'innodb-kv-resource-mapping-v1'
    for key, expected in profile['expected_variables'].items():
        actual = settings['variables'].get(key)
        assert actual == expected, f'InnoDB variable drift: {key}: {actual!r} != {expected!r}'

