#!/usr/bin/env bash
# Small adapter/accounting correctness gate, NOT a performance comparison.
# Keep its fresh synthetic store/logs for inspection; never touches raw devices.
set -Eeuo pipefail
binary=$(realpath -e "${1:?usage: test_ycsb_resident_memory.sh YCSB_BINARY}")
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
result=$(mktemp -d /var/tmp/axiom-resident-memory-test.XXXXXXXX)
printf 'result=%s\n' "$result"
MALLOC_ARENA_MAX=16 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_WAL_FSYNC_MS=5 \
  "$binary" -db axiom -threads 4 -P "$repo/tests/storage_pool_ycsb.properties" \
  -p recordcount=500000 -p operationcount=100000 -p loadthreadcount=4 \
  -p runthreadcount=4 -p "axiom.dbpath=$result/db" \
  -p axiom.memtable_shards=4 -p axiom.adaptive_memtable_shards=false \
  -p axiom.memtable_bytes=1048576 \
  -p axiom.memory_sampler=pagemap -p axiom.routing_sample_ms=10 \
  -p axiom.memory_sample_ms=10 -p "axiom.memory_samples_path=$result/memory.tsv" \
  -p "axiom.routing_samples_path=$result/routing.tsv" -s -load -run \
  > "$result/run.log" 2>&1
python3 - "$result" <<'PY'
import csv
import pathlib
import re
import sys
p = pathlib.Path(sys.argv[1])
log = (p / 'run.log').read_text()
assert 'Load operations(ops): 500000' in log
assert 'Run operations(ops): 100000' in log
assert not re.search(r'\[(?:INSERT|READ)[_-]FAILED: Count=[1-9]', log)
assert 'not_found=0 get_error=0 decode_error=0' in log
def rows(name):
    with (p / name).open() as f:
        result = list(csv.DictReader(f, delimiter='\t'))
    assert result and all(None not in r and None not in r.values() for r in result)
    return result
memory = rows('memory.tsv')
periodic = [r for r in memory if r['label'] == 'periodic']
assert periodic and all(r['memory_source'] == 'pagemap-scan' for r in periodic)
for r in periodic:
    assert r['full_details_valid'] == '0'
    assert r['physical_pss_kib'] == r['physical_private_dirty_kib'] == 'NA'
    assert int(r['physical_rss_reconciliation_gap_kib']) == 0
    assert int(r['physical_va_reconciliation_gap_kib']) == 0
settled = [r for r in memory if r['label'] == 'settled']
assert len(settled) == 1 and settled[0]['memory_source'] == 'smaps'
assert settled[0]['full_details_valid'] == '1'
assert settled[0]['physical_pss_kib'] != 'NA'
routes = rows('routing.tsv')
assert any(r['memory_source'] == 'pagemap-scan' and r['physical_accounting_valid'] == '1'
           and int(r['rinne_rss_bytes']) > 0 for r in routes)
assert routes[-1]['memory_source'] == 'smaps'
assert routes[-1]['physical_accounting_valid'] == '1'
print(f'PASS: {len(periodic)} periodic resident samples, full settled cross-check, '
      'classified RSS/VA reconciliation, unchanged physical route numerator, '
      'explicit unavailable details, all requested operations successful')
PY
