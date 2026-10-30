"""Map the recorded RocksDB KV resource profile to exposed MyRocks options.

No common worker cap: the recorded engine's own concurrency is preserved.
Unavailable native RocksDB knobs are explicit comparison limits, never silently
claimed to be equal. MyRocks transactional WAL remains synchronous.
"""
import json
from pathlib import Path


def from_kv(path, allocator):
    baseline = json.loads(Path(path).read_text())
    r = baseline['engines']['rocksdb']
    assert r['compression'] == r['bottommost_compression'] == 'none'
    assert r['allocator'] == 'jemalloc' and not r['write_buffer_manager']
    assert r['compaction_style'] == 0 and r['foreground_fill_cache']
    variables = {
        'rocksdb_block_cache_size': str(r['cache_bytes']),
        'rocksdb_block_size': str(r['table_block_bytes']),
        'rocksdb_cache_index_and_filter_blocks': 'ON' if r['cache_index_and_filter_blocks'] else 'OFF',
        'rocksdb_use_direct_reads': 'ON' if r['direct_reads'] else 'OFF',
        'rocksdb_use_direct_io_for_flush_and_compaction': 'ON' if r['direct_flush_compaction'] else 'OFF',
        'rocksdb_max_background_jobs': str(r['background_jobs']),
        'rocksdb_max_subcompactions': str(r['merge_partitions']),
        'rocksdb_allow_concurrent_memtable_write': 'ON' if r['concurrent_memtable_write'] else 'OFF',
        'rocksdb_bytes_per_sync': str(r['bytes_per_sync']),
        'rocksdb_wal_bytes_per_sync': str(r['wal_bytes_per_sync']),
        'rocksdb_max_open_files': str(r['max_open_files']),
        'rocksdb_db_write_buffer_size': '0',
        'rocksdb_ignore_unknown_options': 'OFF',
    }
    cf = {
        'write_buffer_size': r['write_buffer_bytes'],
        'max_write_buffer_number': r['max_write_buffers'],
        'min_write_buffer_number_to_merge': r['min_write_buffers_to_merge'],
        'level0_file_num_compaction_trigger': r['l0_compaction_trigger'],
        'level0_slowdown_writes_trigger': r['l0_slowdown_trigger'],
        'level0_stop_writes_trigger': r['l0_stop_trigger'],
        'num_levels': r['levels'],
        'max_bytes_for_level_multiplier': r['level_multiplier'],
        'target_file_size_base': r['target_file_size_bytes'],
        'max_bytes_for_level_base': r['level_base_bytes'],
        'level_compaction_dynamic_level_bytes': str(r['dynamic_level_bytes']).lower(),
        'compression': 'kNoCompression', 'bottommost_compression': 'kNoCompression',
    }
    expected = {k.upper(): str(v) for k, v in cf.items()}
    expected['COMPRESSION_TYPE'] = expected.pop('COMPRESSION')
    # MariaDB's information_schema omits zero-valued kNoCompression here.
    # Verify it from RocksDB's persisted effective OPTIONS file instead.
    expected.pop('BOTTOMMOST_COMPRESSION')
    expected['MAX_BYTES_FOR_LEVEL_MULTIPLIER'] = f"{r['level_multiplier']:.6f}"
    expected['LEVEL_COMPACTION_DYNAMIC_LEVEL_BYTES'] = 'ON' if r['dynamic_level_bytes'] else 'OFF'
    expected.update({'TABLE_FACTORY::BLOCK_ALIGN': str(int(r['block_align'])),
        'TABLE_FACTORY::BLOCK_SIZE': str(r['table_block_bytes']),
        'TABLE_FACTORY::CAPACITY': str(r['cache_bytes']),
        'TABLE_FACTORY::CACHE_INDEX_AND_FILTER_BLOCKS': str(int(r['cache_index_and_filter_blocks'])),
        'TABLE_FACTORY::NO_BLOCK_CACHE': str(int(r['no_block_cache'])),
        'TABLE_FACTORY::FILTER_POLICY': 'rocksdb.BuiltinBloomFilter'})
    table = f"block_align={str(r['block_align']).lower()};filter_policy=bloomfilter:{r['bloom_bits_per_key']}:false"
    cf_string = ';'.join(f'{k}={v}' for k,v in cf.items()) + ';block_based_table_factory={' + table + '}'
    arguments = [f'--{key.replace("_", "-")}={value}' for key,value in variables.items()]
    arguments += [f'--rocksdb-default-cf-options={cf_string}']
    return {'profile': 'rocksdb-kv-resource-mapping-v1', 'baseline': str(Path(path).resolve()),
        'options': arguments, 'expected_variables': variables, 'expected_default_cf': expected,
        'expected_native_cf': {'bottommost_compression': 'kNoCompression'},
        'server_environment': {'LD_PRELOAD': str(Path(allocator).resolve())},
        'not_exposed_by_mariadb': ['enable_pipelined_write', 'write_thread_max_yield_usec', 'write_thread_slow_yield_usec'],
        'limits': ['MyRocks uses its native transactional write path, SQL comparator and bundled RocksDB version.',
                   'RocksDB KV WAL-off is intentionally replaced by durable relational commits.',
                   'Native SQL metadata/transaction memory is measured, not assumed to fit the memtable budget.']}


def verify(profile, settings):
    for key, expected in profile['expected_variables'].items():
        actual = settings['variables'].get(key)
        assert actual == expected, f'MyRocks variable drift: {key}: {actual!r} != {expected!r}'
    cf = {row[1]: row[2] for row in settings['cf_options'] if row[0] == 'default'}
    for key, expected in profile['expected_default_cf'].items():
        assert cf.get(key) == expected, f'MyRocks column-family drift: {key}: {cf.get(key)!r} != {expected!r}'
    for key, expected in profile['expected_native_cf'].items():
        actual = settings['native_options']['CFOptions "default"'].get(key)
        assert actual == expected, f'MyRocks persisted option drift: {key}: {actual!r} != {expected!r}'
