#!/usr/bin/env python3
"""Compare saved device counters; keep different scales and incomplete runs explicit."""
import csv
import datetime
import io
import json
import re
from pathlib import Path

R = Path(__file__).resolve().parent
DEST = (R, Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
        Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service'))

def read(path):
    return json.loads(path.read_text())

def sample_total(packet, old=False):
    path = packet / ('resource-samples.jsonl' if old else 'resources.jsonl')
    first = last = None
    count = 0
    for line in path.open():
        row = json.loads(line)
        if first is None:
            first = row
        last = row
        count += 1
    if old:
        rd = last['device_read_bytes'] - first['device_read_bytes']
        wr = last['device_write_bytes'] - first['device_write_bytes']
    else:
        rd = (last['device_stat'][2] - first['device_stat'][2]) * 512
        wr = (last['device_stat'][6] - first['device_stat'][6]) * 512
    assert rd >= 0 and wr >= 0 and count > 1
    return dict(read_bytes=rd, write_bytes=wr, total_bytes=rd+wr,
                first_sample_utc=first['utc'], last_sample_utc=last['utc'], samples=count,
                source=str(path), scope='Native process first-to-last sample, including load and cleanup; excludes separate reopen.',
                boundary_caveat=('Five-second sampling misses several seconds at the edges.' if old else
                                 'One-second sampling; final interval before process exit may be omitted.'))

def merge_input(packet):
    sizes = []
    completed = 0
    for line in (packet/'run.log').open():
        match = re.search(r'cooperative-plan out=bucket-\d+.*?input-work-bytes=(\d+)', line)
        if match:
            sizes.append(int(match[1]))
        completed += bool(re.search(r'\[tiering\] merge bucket-\d+ phases:', line))
    return dict(planned_input_bytes=sum(sizes), parsed_plans=len(sizes), completion_lines=completed,
                scope='Planned input payload counted once per merge; not read-plus-write device traffic. Interleaved log lines can leave small coverage gaps.')

def current(packet, historical_reopen_skipped=False):
    data = read(packet/'summary.json')
    if historical_reopen_skipped:
        assert packet == R/'september-control/a5b'
        assert data['state'] == 'MEASURED_PASS_REOPEN_SKIPPED'
        stop = read(packet/'september-reopen-stop-request.json')
        assert stop['state'] == 'REOPEN_STOPPED_USER_REQUEST' and stop['consumed'] is True
        assert read(packet/'native-result.json')['returncode'] == 0
        assert read(packet/'historical-validation.json')['validation'] == 'PASS'
        assert data['sharing_validation']['state'] == 'PASS'
    else:
        assert read(packet/'run-status.json')['state'] == 'PASS'
        assert data['state'] == 'PASS' and data['reopen'] == 'PASS'
    assert data['exit_status'] == 0
    return dict(packet=str(packet), records=data['records'], operations=data['phases']['run']['operations'],
                load_ops_s=data['phases']['load']['ops_s'], workload_ops_s=data['phases']['run']['ops_s'],
                peak_rss_kib=data['peak_rss_kib'], reopen=data['reopen'], device=sample_total(packet), merge_inputs=merge_input(packet))

def historical(letter):
    base = 'axiom-shared-cache-idle.20260923.tdwb42h0' if letter in 'ABCD' else 'axiom-shared-cache-ef.20260923.3pt1_wi1'
    packet = Path('/home/ubuntu')/base/'runs'/letter
    data = read(packet/'summary.json')
    assert data['validation'] == 'PASS'
    if letter in 'ABCD':
        source = packet/'comparison-vs-original-sharing.json'
        stats = read(source)['candidate']
    else:
        source = packet/'standalone-analysis.json'
        stats = read(source)
    raw = stats['whole_process_sampled_resources_including_load_cleanup']
    rd, wr = (round(raw[k]*2**30) for k in ('read_GiB','write_GiB'))
    return dict(packet=str(packet), records=data['records'], operations=data['transactions'],
                load_ops_s=data['metrics']['Load throughput(ops/sec)'],
                workload_ops_s=data['metrics']['Run throughput(ops/sec)'],
                device=dict(read_bytes=rd,write_bytes=wr,total_bytes=rd+wr,source=str(source),
                            scope='Native process sampled interval including load and cleanup; excludes separate reopen.',
                            boundary_caveat='Archived analysis uses wholly enclosed 250ms samples and second-resolution phase boundaries.'),
                merge_inputs=merge_input(packet))

def main():
    rows = []
    for letter in 'ABCDEF':
        old = historical(letter)
        packet = R/'ycsb-size-distance-v23-full5b'/(letter.lower()+'5b')
        resumed = R/'ycsb-size-distance-v23-resume5b'/(letter.lower()+'5b')
        if (resumed/'run-status.json').exists():
            packet = resumed
        state = read(packet/'run-status.json').get('state') if (packet/'run-status.json').exists() else 'PENDING'
        if (packet/'stop-receipt.json').exists() and read(packet/'stop-receipt.json')['state'] == 'STOPPED_INCOMPLETE':
            state = 'STOPPED_INCOMPLETE'
        row = dict(workload=letter,september=old,current=None,current_state=state)
        if state == 'PASS':
            row['current'] = current(packet)
            assert row['current']['records'] == old['records'] and row['current']['operations'] == old['operations']
            row['total_io_change_pct'] = 100*(row['current']['device']['total_bytes']/old['device']['total_bytes']-1)
        rows.append(row)
    prior = read(R/'assessment-waloff-results.json')
    yesterday = {}
    for letter, data in prior['results'].items():
        packet = Path(data['packet'])
        yesterday[letter] = dict(packet=str(packet),records=data['load']['operations'],operations=data['run']['operations'],
                                 engine_version=data['measured_engine_version'],original_reopen_status=data['original_reopen_status'],
                                 device=sample_total(packet,True),merge_inputs=merge_input(packet))
    control = R/'september-control/a5b'
    state = read(control/'run-status.json')['state']
    if (control/'completion.json').exists():
        state = read(control/'completion.json')['state']
    result = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),units='Bytes and decimal TB (10^12 bytes)',
                  matched_5b=rows,previous_current_a=current(R/'ycsb-rolling-pressure-5b/a5b'),
                  candidate_e_gate=current(R/'ycsb-size-distance-v23/e5b'),
                  october21_1b=yesterday,september_engine_rerun_state=state,
                  september_engine_rerun=(current(control, state=='MEASURED_PASS_REOPEN_SKIPPED')
                      if state in ('PASS','MEASURED_PASS_REOPEN_SKIPPED') else None),
                  caveats=[
                      'September used scheduler OFF and FPR2.5%; the current engine uses scheduler ON and FPR5%. Other representative settings match.',
                      'October21 runs used 1B initial records and rolling bottom OFF; do not compare their raw totals as matched 5B engine efficiency.',
                      'October21 E used 30M operations versus 200M at5B; October21 read-only C was retained from the WAL-ON series and is not in this WAL-OFF set.',
                      'October21 D originally failed reopening; the preserved assessment records its later recovery. Do not relabel the original as passing.',
                      'The E gate is separate from the requested full-matrix E rerun. Interrupted D has no complete total.',
                      'These are host-device read/write bytes, not NAND bytes. Counters include metadata and all engine I/O classes.',
                  ])
    output=io.StringIO(); writer=csv.writer(output)
    writer.writerow(['workload','current_state','September_read_TB','September_write_TB','September_total_TB','current_read_TB','current_write_TB','current_total_TB','total_change_pct'])
    for row in rows:
        old=row['september']['device'];cur=row['current']['device'] if row['current'] else None
        writer.writerow([row['workload'],row['current_state'],*[old[k]/1e12 for k in ('read_bytes','write_bytes','total_bytes')],
                         *([cur[k]/1e12 for k in ('read_bytes','write_bytes','total_bytes')] if cur else ['','','']),row.get('total_io_change_pct','')])
    for dest in DEST:
        (dest/'device-io-version-comparison.json').write_text(json.dumps(result,indent=2)+'\n')
        (dest/'device-io-version-comparison.csv').write_text(output.getvalue())
    print(output.getvalue(),end='')

if __name__=='__main__':
    main()
