"""Write the reviewable checkpoint from completed, preserved measurements."""
from pathlib import Path
import datetime, hashlib, json, shutil, subprocess

P = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-pressure-service')
C = W/'bench/checkpoints/20261027-page-checksums'
def read(path): return json.loads(path.read_text())
def write(path, value): path.write_text(json.dumps(value, indent=2) + '\n')
def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
r = read(P/'performance-analysis.json')
labels = {'tx': 'accepted_pre_checksum', 'a5b': 'accepted_pre_checksum', 'e5b': 'accepted_pre_checksum_repeat'}
metrics = {name: r['comparisons'][name][label]['metrics'] for name, label in labels.items()}
utc = datetime.datetime.now(datetime.timezone.utc).isoformat()
acceptance = {'state': 'USER_ACCEPTED', 'utc_recorded': utc,
              'user_statement': 'Ok this all seems within noise - nice',
              'scope': 'Acceptance of the implemented checksum step and completed TX/A5B/E5B results; no commit or configuration change requested.',
              'evidence_limit': 'User acceptance does not establish statistical equivalence or prove that every measured delta is machine noise.'}
write(P/'user-acceptance.json', acceptance)
r['user_acceptance'] = acceptance
write(P/'performance-analysis.json', r)

lines = ['# Page checksums: implementation and representative measurements', '',
         'Completed 2026-10-27. The user accepted the observed variation: “Ok this all seems within noise - nice”. All measured negative and positive deltas are retained below. This completes the checksum implementation and requested benchmark sequence; the broader publishable-product objective remains open.', '',
         'Each 4096-byte page carries a four-byte XXH3 trailer. Writers finalize it once; readers verify storage reads before decoding or cache admission. Verified cache hits do not rehash. There is no new per-page/per-key state, checksum allocation, lock, extra I/O or dependency. Existing runs remain readable; new output uses metadata v8/page format 2. The existing durable file-number reservation prevents old binaries from opening the new format unsafely.', '',
         '## Throughput', '',
         'The closest controls are the accepted deletion candidate’s TX and A runs and its accepted E repeat. These controls precede the subsequent durability hardening and checksum work. Settings and the shared harness are unchanged; request streams are independently seeded.', '',
         '| Workload | With checksums | Closest control | Change |',
         '| --- | ---: | ---: | ---: |']
for name, display in [('tx', 'TX, synchronous commits/s'), ('a5b', 'A, ops/s'), ('e5b', 'E, ops/s')]:
    m = metrics[name]['committed_s' if name == 'tx' else 'run_ops_s']
    lines.append(f"| {display} | {m['candidate']:,.2f} | {m['reference']:,.2f} | {m['change_percent']:+.2f}% |")
lines += ['', 'A is 2.85% slower than its closest control; the result is not discarded. TX and E throughput are essentially unchanged at this level of evidence. Independent single runs do not prove zero checksum overhead or establish that all differences are noise.', '',
          '| Load | With checksums, inserts/s | Closest control | Change |', '| --- | ---: | ---: | ---: |']
for name in labels:
    m = metrics[name]['load_records_s' if name == 'tx' else 'load_ops_s']
    lines.append(f"| {name.upper()} | {m['candidate']:,.0f} | {m['reference']:,.0f} | {m['change_percent']:+.2f}% |")
lines += ['', 'All retained E workload results are shown to avoid selecting a favorable control:', '',
          '| E run | Ops/s | Cleanup, s |', '| --- | ---: | ---: |']
for row in r['e_retained_runs']:
    phase = row['phases']['run']
    lines.append(f"| {row['label']} | {phase['ops_s']:,.0f} | {phase['cleanup_seconds']:.4f} |")
phase = r['runs']['e5b']['summary']['phases']['run']
lines.append(f"| Checksums | {phase['ops_s']:,.0f} | {phase['cleanup_seconds']:.4f} |")
lines += ['', '## Latency, cleanup and memory', '',
          '| Metric | With checksums | Closest control | Change |', '| --- | ---: | ---: | ---: |']
for name, key, display in [
    ('tx', 'committed_latency_p99_upper_us', 'TX p99 upper bound, us'),
    ('tx', 'committed_latency_p999_upper_us', 'TX p99.9 upper bound, us'),
    ('tx', 'committed_latency_max_us', 'TX maximum, us'),
    ('a5b', 'READ_latency_us_99', 'A read p99, us'),
    ('a5b', 'READ_latency_us_99.9', 'A read p99.9, us'),
    ('a5b', 'UPDATE_latency_us_99', 'A update p99, us'),
    ('e5b', 'SCAN_latency_us_99', 'E scan p99, us'),
    ('e5b', 'SCAN_latency_us_99.9', 'E scan p99.9, us'),
    ('e5b', 'SCAN_latency_us_Max', 'E scan maximum, us'),
    ('a5b', 'cleanup_seconds', 'A cleanup, s'),
    ('e5b', 'cleanup_seconds', 'E cleanup, s'),
    ('a5b', 'workload_including_cleanup_ops_s', 'A including cleanup, ops/s'),
    ('e5b', 'workload_including_cleanup_ops_s', 'E including cleanup, ops/s')]:
    m = metrics[name][key]
    lines.append(f"| {display} | {m['candidate']:,.3f} | {m['reference']:,.3f} | {m['change_percent']:+.2f}% |")
for name in labels:
    m = metrics[name]['peak_rss_kib']
    lines.append(f"| {name.upper()} peak RSS, GiB | {m['candidate']/2**20:.3f} | {m['reference']/2**20:.3f} | {m['change_percent']:+.2f}% |")
tail = r['tx_lifecycle_comparison']['sampled_post_measurement_tail_seconds']
whole = r['tx_lifecycle_comparison']['sampled_native_seconds']
lines += ['', f"TX’s post-measurement validation/close/reopen tail was {tail['candidate']:.2f}s versus {tail['reference']:.2f}s (+{tail['change_percent']:.2f}%). This includes validation and is not a pure cleanup timer. Sampled whole-native time was {whole['candidate']:.2f}s versus {whole['reference']:.2f}s (+{whole['change_percent']:.2f}%). Sampling granularity is approximately one second. The older v32 control also had a longer tail than the closest control; all three are preserved in the JSON report.", '',
          'A whole-native elapsed time was 1634s versus 1631s, and reopen was 137s versus 135s. E whole-native elapsed time was 2277s versus 2239s, and reopen was 150s in both. Consequently the workload throughput table is not a claim that every phase became faster.', '',
          '## Routing and configuration', '',
          '| Metric | A | E |', '| --- | ---: | ---: |']
for key, display in [('routing_bytes_without_fences', 'Routing bytes, excluding fences'),
                     ('routing_bpe_without_fences', 'Routing bits per physical route, excluding fences'),
                     ('routing_query_fpr', 'Measured negative-query FPR'),
                     ('routing_mean_false_candidates', 'Mean false candidates per negative query')]:
    values = [metrics[name][key]['candidate'] for name in ('a5b','e5b')]
    lines.append(f'| {display} | {values[0]} | {values[1]} |')
lines += ['', 'Both A/E routing-memory reports satisfy the unchanged transient bound in all 272 recorded profiles per arm. The analysis does not use known-discontinuous device timing counters to infer device latency.', '',
          'A and E each use a fresh 5B load, 16 loader threads and 96 workload threads. A performs 1B operations (50% reads/50% updates); E performs 200M operations (95% scans/5% inserts, uniform scan lengths 1–100). Both are Zipfian with WAL off, the same raw NVMe pool, glibc/16 arenas, 2432 MiB pipeline, 32 shards at 45.625 MiB each, 8 flush workers, 4 compaction workers, 2 merge partitions, K=8, rolling bottom enabled and 5% target FPR. Page-cache floors are 69,614 MiB for A and 82,202 MiB for E, with existing pipeline sharing. These are large-cache results, not small-cache qualification.', '',
          'TX retains its separate established profile: 999,561,142 initial entries, 16 loaders, 96 callers, 600s warmup and 1800s measurement, synchronous WAL and a 608 MiB pipeline. No A/E setting was copied into TX.', '',
          '## Qualification and preservation', '',
          '- 107/107 release checks and 107/107 ASan/UBSan checks passed.',
          '- Four exact-final-core compatibility cases passed: raw/public APIs × directory/pool storage. Old SSTs remained unchanged on open; the old binary refused upgraded databases without modifying any file.',
          '- Bit damage, continuation/empty pages, point/scan/MultiGet/iterator propagation, ingest, compaction failure and cache admission are covered. Cache-hit tests count zero additional checksum verifications. The preserved baseline fails the new corruption regression as expected.',
          '- TX initial, updated and reopened models passed. A/E operation counts and 10,000-key reopen checks passed. A completed 499,980,944 reads and 500,019,056 updates; E completed 189,998,189 scans and 10,001,811 inserts.',
          '- Every owned namespace was archived and retired. All 5,905 pre-existing pool entries and 184,707,710,976 allocated bytes were preserved. Device permissions were restored to root:disk 0660; no benchmark remains active.',
          '- Source, binary and tooling identity was verified after the sequence. Only documentation was updated afterward, with a separate delta receipt. No commit was made.', '',
          'A 32-bit checksum is probabilistic corruption detection, not authentication or page identity protection. Legacy pages remain unchecked until rewritten through normal compaction. Broader product readiness, branch consolidation, packaging/CI, operations work and the remaining evaluation are still open.', '',
          '## Evidence', '',
          f'- Full packet, logs, binaries, frozen source, configurations and preserved controls: `{P}`.',
          '- [Complete machine-readable analysis](performance-analysis.json), [qualification](qualification-status.json), [status](status.json), and [user acceptance](user-acceptance.json).',
          '- The packet’s `candidate-manifest.json`, `benchmark-build.json`, `tooling-manifest.json`, per-arm launch receipts and archived lifecycle records bind the exact evaluated implementation. Benchmark guards reject profile drift before execution.', '']
text = '\n'.join(lines)
(P/'RESULTS.md').write_text(text)
(C/'README.md').write_text(text)
for name in ('performance-analysis.json','qualification-status.json','user-acceptance.json','candidate-manifest.json','changed-files.json','benchmark-build.json'):
    shutil.copy2(P/name,C/name)
manifest = read(P/'candidate-manifest.json')
changes = {}
for name, expected in manifest['files'].items():
    actual = sha(W/name)
    assert sha(Path(manifest['snapshot'])/name) == expected
    if actual != expected: changes[name] = {'qualified_sha256': expected, 'current_sha256': actual}
assert set(changes) == {'docs/format_v2.md','docs/production/ACTIVE.md'}, changes
check = subprocess.run(['git','diff','--check'],cwd=W,capture_output=True,text=True)
assert check.returncode == 0, check.stdout + check.stderr
build = read(P/'benchmark-build.json')
assert build['source_manifest_sha256'] == sha(P/'candidate-manifest.json')
assert build['qualification_sha256'] == sha(P/'qualification-status.json')
for path, expected in build['binaries'].items(): assert sha(Path(path)) == expected
for name, expected in read(P/'tooling-manifest.json')['files'].items(): assert sha(P/name) == expected, name
for path, expected in read(P/'derivation-inputs.json')['sha256'].items(): assert sha(Path(path)) == expected, path
verification = {'state':'PASS','utc':utc,'qualified_source_files':len(manifest['files']),
    'production_and_test_source_unchanged_after_qualification':True,
    'binary_tooling_and_reference_integrity':'PASS',
    'post_run_documentation_changes':changes,'diff_check_returncode':check.returncode,
    'benchmark_sequence_complete':True,'parent_product_complete':False,
    'performance_analysis_sha256':sha(P/'performance-analysis.json'),'results_sha256':sha(P/'RESULTS.md')}
write(P/'final-verification.json',verification);write(C/'final-verification.json',verification)
status = read(P/'status.json')
status.update(state='COMPLETE_USER_ACCEPTED',utc=utc,active_unit=None,active_packet=None,next_sequence=[],
    performance_acceptance='User accepted the observed variation; all deltas and limits remain recorded.',
    e5b='PASS lifecycle: 179365 ops/s; +0.6137% versus accepted pre-checksum repeat; all E controls retained',
    checksum_task_complete=True,parent_product_complete=False,report=str(C/'README.md'),
    remaining_parent_work='Branch consolidation and broader publishable-product roadmap; no commit or unrelated next-stage work performed.')
write(P/'status.json',status);write(C/'status.json',status)
print('PASS report, acceptance, completed checkpoint and documentation-only post-run source verification')
