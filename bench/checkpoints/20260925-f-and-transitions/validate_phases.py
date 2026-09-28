#!/usr/bin/env python3
"""Exact successful-operation, phase ownership, histogram and native-error gates."""
import argparse
import collections
import json
import math
import pathlib
import re

ALLOWED = {'C': {'READ': 1.0}, 'A': {'READ': .5, 'UPDATE': .5},
           'E': {'SCAN': .95, 'INSERT': .05},
           'M1': {'READ': .5, 'UPDATE': .2, 'INSERT': .1, 'READMODIFYWRITE': .1, 'SCAN': .1}}


def require(ok, why):
    if not ok:
        raise ValueError(why)


def records(path):
    events = collections.defaultdict(list)
    with path.open() as f:
        for line in f:
            item = json.loads(line)
            events[item['event']].append(item)
    return events


def check_metrics(path, expected_records, expected_schedule, clients):
    events = records(path)
    def one(name):
        require(len(events[name]) == 1, 'missing/duplicate ' + name)
        return events[name][0]
    config, load, final, complete = map(one, ('config', 'load_final', 'run_final', 'complete'))
    one('prepare_for_run')
    epoch = one('run_epoch')
    require(complete['valid'] is True and complete['call_counts_match'] is True, 'native validity/accounting')
    require(not complete['error'], 'native driver error')
    require(config['recordcount'] == expected_records, 'record count')
    require(config['run_clients'] == clients, 'workload clients')
    require(len(final['slots']) == len(config['schedule']) + 1, 'phase metric slots')
    actual_schedule = ','.join(f"{p['name']}:{(p['end_us']-p['begin_us'])//1000}" for p in config['schedule'])
    require(actual_schedule == expected_schedule, 'schedule mismatch')
    if config.get('locality', 'fixed') == 'zipfian-mirror':
        require(config['locality_theta'] == '0.8', 'qualified locality theta')
        require(config['locality_directions'] == 'forward,reverse,forward', 'locality mapping schedule')
        require(len(config['schedule']) == 3 and all(p['name'] == 'C' for p in config['schedule']),
                'moving-locality operation mix')
        require(config['insert_budget'] == 0 and config['insertorder'] == 'hashed' and
                config['keyencoding'] == 'uint64be', 'fixed loaded locality domain/encoding')
        require(config['generator_init_us'] >= 0, 'generator initialization accounting')
    cursor = 0
    for i, phase in enumerate(config['schedule'], 1):
        require(phase['slot'] == i and phase['begin_us'] == cursor and phase['end_us'] > cursor,
                'noncontiguous phase boundaries')
        cursor = phase['end_us']
    require(cursor == complete['scheduled_us'] and complete['run_us'] >= cursor, 'incomplete timed run')
    require(load['slots'][0]['calls']['INSERT']['count'] == expected_records, 'exact successful load')
    require(set(load['slots'][0]['calls']) == {'INSERT'}, 'unexpected load call')
    for slot in final['slots']:
        for kind in ('calls', 'logical'):
            for op, counter in slot[kind].items():
                require(op in {'READ', 'UPDATE', 'INSERT', 'SCAN', 'READMODIFYWRITE'}, 'failed/unsupported operation')
                require(counter['count'] == counter['histogram_count'] and counter['histogram_overflow'] == 0,
                        'lost latency samples')
                if kind == 'logical':
                    require(sum(counter['latency_log2_us'].values()) == counter['count'],
                            'lost interval histogram samples')
                values = [counter[k] for k in ('p50_us', 'p95_us', 'p99_us', 'p999_us')]
                require(all(math.isfinite(x) and x >= 0 for x in values) and values == sorted(values), 'latency order')
        require(slot['scan_rows'] <= slot['scan_requested_rows'], 'excess returned scan rows')
    phase_results = []
    total_inserted = 0
    for p, s in zip(config['schedule'], final['slots'][1:]):
        logical = {op: c['count'] for op, c in s['logical'].items()}
        calls = {op: c['count'] for op, c in s['calls'].items()}
        require(set(logical) <= set(ALLOWED[p['name']]), 'operation admitted to wrong phase')
        n = sum(logical.values())
        for op, fraction in ALLOWED[p['name']].items():
            tolerance = max(.01 * n, 6 * math.sqrt(n * fraction * (1 - fraction))) + clients
            require(abs(logical.get(op, 0) - fraction * n) <= tolerance, 'wrong phase mix: ' + op)
        rmw = logical.get('READMODIFYWRITE', 0)
        expected = {op: logical.get(op, 0) + (rmw if op in ('READ', 'UPDATE') else 0)
                    for op in ('READ', 'UPDATE', 'INSERT', 'SCAN')}
        require(calls == {op: n for op, n in expected.items() if n}, 'logical versus engine call accounting')
        if config.get('locality') == 'zipfian-mirror':
            require(n > 0 and s['read_value_bytes'] == 120 * n and
                    s['supplied_key_bytes'] == 8 * n and s['write_value_bytes'] == 0,
                    'moving-locality useful bytes/counts')
        seconds = (p['end_us'] - p['begin_us']) / 1e6
        require(0 <= s['late_completions'] <= min(n, clients), 'late completion bound')
        require(s['slot'] == p['slot'], 'metric slot mismatch')
        total_inserted += logical.get('INSERT', 0)
        phase_results.append(dict(name=p['name'], slot=p['slot'], seconds=seconds,
                                  logical_transactions=n, admitted_successful_tx_s=n / seconds,
                                  within_deadline_tx_s=(n - s['late_completions']) / seconds,
                                  late_completions=s['late_completions'],
                                  tail_us=max(0, s['completion_us_max'] - p['end_us']),
                                  scan_rows=s['scan_rows'], scan_rows_s=s['scan_rows'] / seconds,
                                  returned_value_bytes=s['read_value_bytes'],
                                  written_value_bytes=s['write_value_bytes'], logical=s['logical'], calls=s['calls']))
    require(complete['acknowledged_last_key'] == expected_records + total_inserted - 1,
            'insert frontier mismatch or lost acknowledgements')
    require(total_inserted <= config['insert_budget'], 'insertion horizon exceeded')
    require(final['slots'][0] == load['slots'][0], 'load accounting changed during workload')
    return dict(config=config, load=load, final=final, complete=complete, epoch=epoch,
                phases=phase_results, load_inserts_s=expected_records * 1e6 / complete['load_us'])


def fields(line):
    return dict(re.findall(r'([A-Za-z0-9_.]+)=([^\s\]]+)', line))


def check_native(text, engine, full_scale, sharing, metrics, cache_bytes=None, cache_shard_bits=None,
                 expected_read_misses=0, splinter_disk_bytes=None):
    # Explicit capacity-study expectations; omitted arguments preserve the
    # qualified microcache settings, never infer an expected value from output.
    if cache_bytes is not None:
        require(type(cache_bytes) is int and cache_bytes > 0, 'positive expected cache capacity')
    if cache_shard_bits is not None:
        require(engine == 'rocks' and type(cache_shard_bits) is int and 0 <= cache_shard_bits <= 19,
                'explicit Rocks cache shard bits')
    if splinter_disk_bytes is not None:
        require(engine == 'splinter' and type(splinter_disk_bytes) is int and
                0 < splinter_disk_bytes <= 2199023255552 and splinter_disk_bytes % 131072 == 0,
                'explicit Splinter scratch capacity within authorized extent')
    require(not re.search(r'FATAL:|terminate called|Assertion .*failed|Segmentation fault|PHASE_DRIVER_ERROR', text),
            'fatal native diagnostic')
    def tagged(prefix):
        return [line for line in text.splitlines() if line.startswith(prefix)]
    def one(prefix):
        lines = tagged(prefix)
        require(len(lines) == 1, 'missing/duplicate native record: ' + prefix)
        return fields(lines[0])
    def zero(prefix, names):
        lines = tagged(prefix)
        require(lines, 'missing ' + prefix)
        for line in lines:
            f = fields(line)
            require(all(f.get(k) == '0' for k in names), 'error counter ' + prefix)
    if engine == 'axiom':
        cfg = one('AXIOM_CONFIG ')
        require(cfg.get('wal') == 'disabled' and cfg.get('rolling_bottom') == '1', 'Axiom WAL/geometry')
        require(cfg.get('trl_governor_fpr') == '0.025', 'Axiom target FPR')
        pc = one('[config] page_cache_bytes=')
        floor = 65536 if cache_bytes is None else cache_bytes
        pages = floor // 4096
        shards = min(pages, 64)
        slots = pages // shards * shards if shards else 0
        require(pc.get('page_cache_bytes') == str(floor) and pc.get('slots') == str(slots),
                'obligatory cache floor')
        require(('[config] page_cache_share_pipeline=1' in text) == sharing, 'sharing mode')
        require(type(expected_read_misses) is int and expected_read_misses >= 0, 'expected missing count')
        observed = one('[axiom-ycsb-read-failures]')
        require(int(observed['not_found']) == expected_read_misses, 'native NotFound vs confirmed expected misses')
        zero('[axiom-ycsb-read-failures]', ('get_error', 'decode_error'))
        zero('[axiom-wal-sync]', ('requests', 'completions', 'busy_skips', 'errors', 'busy'))
        require(not tagged('[axiom-wal-write-pipeline]'), 'WAL activity while disabled')
        zero('[axiom-scan] phase=foreground ', ('scan_errors', 'db_errors', 'decode_errors'))
        scan = one('[axiom-scan] phase=foreground ')
        expected_scans = sum(p['calls'].get('SCAN', {}).get('count', 0) for p in metrics['phases'])
        require(int(scan['adapter_scans']) == expected_scans, 'native scan count')
        require(int(scan['adapter_items']) == sum(p['scan_rows'] for p in metrics['phases']), 'native scan rows')
        if full_scale:
            for k, v in {'storage_backend': 'raw', 'storage_path': '/dev/nvme2n1',
                         'memtable_pipeline_budget_bytes': '637534208',
                         'memtable_bytes_per_shard': '11960320'}.items():
                require(cfg.get(k) == v, 'Axiom native setting ' + k)
            pool = one('[axiom-storage] phase=settled ')
            require(pool.get('capacity_bytes') == '2199023255552', 'Axiom raw capacity')
        require('rolling_relative_sizing=1 reference=largest_next_tier_run' in text, 'sizing policy')
        require('optional_pressure=foreground_scan_get_write' in text, 'foreground pressure policy')
    elif engine == 'rocks':
        require(tagged('ROCKS_WAL ') == ['ROCKS_WAL enabled=0 sync=0'], 'Rocks WAL configuration')
        cfg = one('ROCKS_CONFIG ')
        require(cfg.get('preset') == 'meta_direct_microcache' and cfg.get('direct_reads') == '1' and
                cfg.get('direct_flush_compaction') == '1', 'Rocks direct-I/O preset')
        cache = one('ROCKS_MICROCACHE ')
        capacity = 65536 if cache_bytes is None else cache_bytes
        shard_bits = 0 if cache_shard_bits is None else cache_shard_bits
        require(cache.get('capacity_bytes') == str(capacity), 'Rocks cache capacity')
        require(cache.get('num_shard_bits') == str(shard_bits) and
                cache.get('shards') == str(1 << shard_bits), 'Rocks cache sharding')
        require(cache.get('strict_capacity_limit') == '0' and
                cache.get('cache_entry_metadata_charge') == 'full' and
                cache.get('table_reader_metadata_charge') == 'disabled' and
                cache.get('file_metadata_charge') == 'disabled', 'Rocks cache accounting policy')
        zero('ROCKS_STATE ', ('background_errors',))
        wait = tagged('[rocksdb] WaitForCompact(flush=true,close_db=true)')
        require(len(wait) == 1 and wait[0].endswith('status=OK'), 'Rocks cleanup drain')
    elif engine == 'splinter':
        profiles = [fields(line) for line in tagged('SplinterDB phase: ')]
        require([p.get('phase') for p in profiles] == ['load', 'run'], 'Splinter lifecycle profiles')
        for p in profiles:
            require(p.get('use_log') == '0' and int(p['io_flags']) & 16384, 'Splinter WAL/direct-I/O')
            require(p.get('thread_capacity') == '128', 'Splinter registered-thread capacity')
            if cache_bytes is not None:
                require(p.get('cache_bytes') == str(cache_bytes), 'Splinter expected cache capacity')
        require(len(tagged('SplinterDB transition: ')) == 1, 'extra Splinter preparation/reopen')
        if full_scale:
            for p in profiles:
                for k, v in {'cache_bytes': str(6442450944 if cache_bytes is None else cache_bytes),
                             'memtable_bytes': '201326592',
                             'checkpoint_bytes': '4563402752',
                             'disk_bytes': str(1211180777472 if splinter_disk_bytes is None else splinter_disk_bytes),
                             'page_bytes': '4096', 'extent_bytes': '131072', 'memtable_bg': '2',
                             'disable_scan_prefetch': '1', 'filter_hash_bits': '26'}.items():
                    require(p.get(k) == v, 'Splinter native setting ' + k)
            require(profiles[0]['normal_bg'] == '32' and profiles[1]['normal_bg'] == '16', 'Splinter background clients')
            require(metrics['config']['load_clients'] == 16, 'Splinter full-scale load clients')
        require(profiles[0]['clients'] == str(metrics['config']['load_clients']) and
                profiles[1]['clients'] == str(metrics['config']['run_clients']), 'Splinter foreground clients')
    else:
        raise ValueError('unknown engine')
    return {'validation': 'PASS', 'engine': engine, 'wal_enabled': False, 'sharing': sharing}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('--engine', choices=('axiom', 'rocks', 'splinter'), required=True)
    parser.add_argument('--records', type=int, required=True)
    parser.add_argument('--clients', type=int, required=True)
    parser.add_argument('--schedule', required=True)
    parser.add_argument('--sharing', action='store_true')
    args = parser.parse_args()
    result = check_metrics(args.root / 'phases.jsonl', args.records, args.schedule, args.clients)
    result['native'] = check_native((args.root / 'run.log').read_text(), args.engine,
                                    args.records == 5000000000, args.sharing, result)
    if args.records == 5000000000:
        from static_validate import check_telemetry
        result['whole_process_resources'] = check_telemetry(args.root)
    result['validation'] = 'PASS'
    print(json.dumps(result, indent=2))
