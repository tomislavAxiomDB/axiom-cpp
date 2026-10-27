#!/usr/bin/python3
"""One guarded 8-second capture in an explicitly identified large merge body.

Preparation does not launch this program. Supply the new run identity and the
completed candidate build manifest when the coordinator authorizes execution.
The selected merge must follow an explicit rolling-bottom birth, enter that
verified tier's allocation range with two complete source runs, and have a
large byte plan, eight active ranges, streaming storage, and an active body.
Allocation ranges come from the actual preflight configuration and frozen
InitializeRollingTierLayout formula. Input membership is confirmed afterwards
by the merge's own retirement log; no adjacent-log-line association is used.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time

ROOT = Path(__file__).resolve().parent


def save(path, value):
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


class MergeLog:
    def __init__(self, l0_ids=32, general=8):
        self.offset = 0
        self.fragment = b''
        self.line = 0
        self.pending_inputs = {}
        self.active = {}
        self.completed = {}
        self.load_finished = False
        self.l0_ids = l0_ids
        self.general = general
        self.births = {}
        self.live_runs = {}
        self.latest_progress = None

    def tier(self, output):
        number = int(output.split('-')[1])
        return 0 if number < self.l0_ids else 1 + (number-self.l0_ids)//self.general

    def ingest(self, text):
        self.line += 1
        m = re.search(r'rolling-bottom-deepen source-tier=(\d+) new-tier=(\d+) source-runs=(\d+)', text)
        if m:
            self.births[int(m[2])] = dict(source_tier=int(m[1]),
                destination_tier=int(m[2]), source_runs_at_birth=int(m[3]),
                birth_line=self.line, birth_evidence=text)
        if re.match(r'\d{4}-\d\d-\d\d .* sec: \d+ operations;', text):
            self.latest_progress = text
        m = re.search(r'\[tiering\] alloc-out (bucket-\d+)(?:\s|$)', text)
        if m:
            self.pending_inputs.pop(m[1], None)
        m = re.search(r'destination-fold-memory out=(bucket-\d+) ordinary-inputs=(\d+) fused-inputs=(\d+)', text)
        if m:
            self.pending_inputs[m[1]] = dict(ordinary_inputs=int(m[2]),
                inputs=int(m[3]), input_evidence_line=self.line, input_evidence=text)
        m = re.search(r'cooperative-plan out=(bucket-\d+) tasks=(\d+) workers=(\d+) weighted-boundaries=(\d+) active-ranges=(\d+) input-work-bytes=(\d+)', text)
        if m:
            self.active[m[1]] = dict(out=m[1], plan_line=self.line, plan=text,
                tasks=int(m[2]), workers=int(m[3]), active_ranges=int(m[5]),
                input_bytes=int(m[6]), destination_tier=self.tier(m[1]),
                **self.pending_inputs.pop(m[1], {}))
            job = self.active[m[1]]
            destination = job['destination_tier']
            if destination in self.births:
                job['bottom_birth'] = self.births[destination]
                job['complete_source_runs_at_plan'] = [dict(run)
                    for out,run in self.live_runs.items()
                    if self.tier(out) == destination-1]
                job['source_run_count_at_plan'] = len(job['complete_source_runs_at_plan'])
        m = re.search(r'streaming-route-plan out=(bucket-\d+) producers=(\d+) domains=(\d+) active-producers=(\d+)', text)
        if m and m[1] in self.active:
            self.active[m[1]].update(streaming_plan=text, domains=int(m[3]),
                producers=int(m[2]), active_producers=int(m[4]))
        m = re.search(r'route-flip sweep: (bucket-\d+) keys=(\d+).* inputs=(\d+)', text)
        if m and m[1] in self.active:
            self.active[m[1]].update(output_records=int(m[2]), confirmed_inputs=int(m[3]),
                route_count_evidence=text)
        m = re.search(r'free-inputs ((?:bucket-\d+\s+)+)\(out=(bucket-\d+)\)', text)
        if m:
            inputs = re.findall(r'bucket-\d+', m[1])
            if m[2] in self.active:
                self.active[m[2]]['confirmed_input_ids'] = inputs
            for output in inputs:
                self.live_runs.pop(output, None)
        m = re.search(r'end_mono_us=(\d+) elapsed_us=\d+ phase=merge\.producers\.(begin|complete) subject=(bucket-\d+)(?:\s|$)', text)
        if m and m[3] in self.active:
            job = self.active[m[3]]
            job['producer_' + m[2] + '_ns'] = int(m[1]) * 1000
            job['producer_' + m[2] + '_line'] = self.line
            if m[2] == 'complete':
                self.completed[job['plan_line']] = dict(job)
        m = re.search(r'\[tiering\] merge (bucket-\d+) phases:', text)
        if m and m[1] in self.active:
            job = self.active.pop(m[1])
            self.completed[job['plan_line']] = dict(job, completion_line=self.line,
                completion=text)
            self.live_runs[job['out']] = dict(out=job['out'],plan_line=job['plan_line'],
                completion_line=self.line,output_records=job.get('output_records'),
                prior_merge_input_bytes=job['input_bytes'])
        if text.startswith('Load throughput'):
            self.load_finished = True

    def poll(self, path):
        if path.stat().st_size < self.offset:
            raise RuntimeError('native log was truncated')
        with path.open('rb') as stream:
            stream.seek(self.offset)
            data = stream.read()
            self.offset = stream.tell()
        lines = (self.fragment + data).split(b'\n')
        self.fragment = lines.pop()
        for line in lines:
            self.ingest(line.decode(errors='replace'))

    def eligible(self, now_ns, minimum_bytes, minimum_age, destination_tier=5, inputs=2):
        jobs = [dict(j, body_age_seconds=(now_ns-j['producer_begin_ns'])/1e9)
            for j in self.active.values()
            if j['destination_tier'] == destination_tier
            and j.get('bottom_birth', {}).get('source_runs_at_birth') == inputs
            and j.get('source_run_count_at_plan') == inputs
            and j['input_bytes'] >= minimum_bytes and j['tasks'] == 128
            and j['active_ranges'] == 8 and j.get('active_producers') == 8
            and j.get('producer_begin_ns') is not None
            and j.get('producer_complete_ns') is None
            and now_ns-j['producer_begin_ns'] >= minimum_age*1e9]
        return sorted(jobs, key=lambda j: j['producer_begin_ns'])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--build-manifest', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--pid', type=int, required=True)
    parser.add_argument('--start-ticks', required=True)
    parser.add_argument('--timeout-seconds', type=float, default=7200)
    parser.add_argument('--minimum-input-bytes', type=int, default=100*(1 << 30))
    parser.add_argument('--minimum-body-age-seconds', type=float, default=20)
    parser.add_argument('--destination-tier', type=int, default=5)
    parser.add_argument('--input-count', type=int, default=2)
    parser.add_argument('--defer-while-file', type=Path,
        help='Coordinator may create this file to exclude another profiler window.')
    args = parser.parse_args()
    binary = args.binary.resolve()
    manifest = json.loads(args.build_manifest.read_text())
    assert manifest['state'] == 'PASS', manifest.get('state')
    expected = manifest['binaries'][str(binary)]
    assert hashlib.sha256(binary.read_bytes()).hexdigest() == expected
    initial = binary.stat()
    expected_id = (initial.st_dev, initial.st_ino, initial.st_size,
                   initial.st_mtime_ns, initial.st_ctime_ns)
    label = 'load-deep-kernel'
    assert not (ROOT/label).exists(), 'one capture already exists'
    status_path = ROOT/'deep-watcher-status.json'
    preflight = (args.packet/'preflight.log').read_text()
    config_line = next(line for line in preflight.splitlines() if line.startswith('AXIOM_CONFIG '))
    config = dict(re.findall(r'(\w+)=(\S+)', config_line))
    assert config['rolling_bottom'] == '1'
    layout = dict(l0_ids=int(config['lsm_k_l0'])*int(config['l0_max_generations']),
                  general=int(config['lsm_k_general']))
    source_manifest = json.loads(Path(manifest['source_manifest']).read_text())
    frozen_layout = Path(source_manifest['snapshot'])/'src/rolling_tiers.cpp'
    assert hashlib.sha256(frozen_layout.read_bytes()).hexdigest() == source_manifest['files']['src/rolling_tiers.cpp']
    layout.update(source=str(frozen_layout), source_sha256=source_manifest['files']['src/rolling_tiers.cpp'],
        formula='L0 IDs=k_l0*l0_max_generations; tier t>=1 range starts L0_IDs+(t-1)*k_general, span k_general; AddTier appends without moving earlier ranges.')
    save(ROOT/'verified-allocation-layout.json', layout)
    log = MergeLog(layout['l0_ids'], layout['general'])

    def status(state, **extra):
        save(status_path, dict(state=state,
            utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
            pid=args.pid, start_ticks=args.start_ticks, packet=str(args.packet),
            binary=str(binary), binary_sha256=expected,
            build_manifest=str(args.build_manifest), **extra))

    def guard():
        process = Path('/proc')/str(args.pid)
        fields = (process/'stat').read_text().rsplit(')', 1)[1].split()
        assert fields[19] == args.start_ticks and fields[0] not in ('X', 'Z')
        assert os.readlink(process/'exe') == str(binary)
        current = (process/'exe').stat()
        assert (current.st_dev, current.st_ino, current.st_size,
                current.st_mtime_ns, current.st_ctime_ns) == expected_id
        identity = json.loads((args.packet/'native-identity.json').read_text())
        assert identity['native_pid'] == args.pid
        assert str(identity['native_start_ticks']) == args.start_ticks
        assert json.loads((args.packet/'run-status.json').read_text())['state'] == 'RUNNING'

    try:
        guard()
        status('WAITING_FOR_MATCHED_L5_PRODUCER_BODY',
            minimum_input_bytes=args.minimum_input_bytes,
            minimum_body_age_seconds=args.minimum_body_age_seconds,
            destination_tier=args.destination_tier, input_count=args.input_count,
            allocation_layout=layout)
        deadline = time.monotonic()+args.timeout_seconds
        while time.monotonic() < deadline:
            guard()
            log.poll(args.packet/'run.log')
            if log.load_finished:
                raise RuntimeError('load completed without an eligible explicit merge')
            eligible = log.eligible(time.monotonic_ns(), args.minimum_input_bytes,
                args.minimum_body_age_seconds, args.destination_tier, args.input_count)
            deferred = args.defer_while_file and args.defer_while_file.exists()
            if eligible and not deferred:
                selected = eligible[0]
                save(ROOT/'deep-capture-trigger.json', dict(selected=selected,
                    active=list(log.active.values()), log_offset=log.offset,
                    progress=log.latest_progress, monotonic_ns=time.monotonic_ns()))
                status('CAPTURING', selected=selected)
                command = ['sudo', '-n', '/usr/bin/python3', str(ROOT/'capture_kernel.py'),
                    '--pid', str(args.pid), '--start-ticks', args.start_ticks,
                    '--expected-binary', str(binary), '--expected-sha256', expected,
                    '--seconds', '8', '--label', label, '--mode', 'both',
                    '--stack-every', '16']
                with (ROOT/(label+'.stdout')).open('w') as out, (ROOT/(label+'.stderr')).open('w') as err:
                    result = subprocess.run(command, stdout=out, stderr=err)
                assert result.returncode == 0, result.returncode
                guard()
                log.poll(args.packet/'run.log')
                metadata = json.loads((ROOT/label/'metadata.json').read_text())
                assert metadata['aborted'] is None, metadata['aborted']
                final_job = log.completed.get(selected['plan_line'],
                    log.active.get(selected['out'], selected))
                capture_start = metadata['capture_started_monotonic_ns']
                capture_end = metadata['capture_finished_monotonic_ns']
                producer_end = final_job.get('producer_complete_ns', capture_end)
                overlap = max(0, min(producer_end, capture_end) -
                    max(selected['producer_begin_ns'], capture_start))/1e9
                save(ROOT/label/'selected-merge.json', dict(before=selected,
                    after=final_job, producer_body_overlap_seconds=overlap,
                    exact_complete_window=(overlap >= metadata['capture_seconds']-0.000001)))
                with (ROOT/(label+'-summary.stdout')).open('w') as out:
                    subprocess.run(['/usr/bin/python3', str(ROOT/'summarize_kernel.py'),
                        str(ROOT/label)], check=True, stdout=out)
                status('COMPLETE', selected=selected, command=command,
                    producer_body_overlap_seconds=overlap, capture=str(ROOT/label),
                    note='One capture only. No automatic repeat for incomplete overlap.')
                return
            time.sleep(2)
        raise TimeoutError('no eligible large multi-input merge before watcher deadline')
    except BaseException as error:
        status('FAILED', error=repr(error))
        raise


if __name__ == '__main__':
    main()
