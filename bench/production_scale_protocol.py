#!/usr/bin/env python3
"""Stage protocol for the separate fixed-keyspace production scale test.

No database, device, process or machine-control operations occur on import.
Growth completion is authoritative only after the native process exits zero,
every assigned insert succeeds, and the JSONL completion matches the request.
"""
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def properties(argv):
    result = {}
    for i, arg in enumerate(argv):
        if arg == '-p':
            require(i + 1 < len(argv) and '=' in argv[i + 1], 'invalid property argument')
            key, value = argv[i + 1].split('=', 1)
            require(key not in result, 'duplicate property: ' + key)
            result[key] = value
    return result


def stage_args(base, records, label, output, *, seconds=None, inserts=0, verify=False, profile='A'):
    """Change only workload parameters; preserve all engine/resource settings."""
    require(type(records) is int and 0 < records < 2**64, 'invalid existing keyspace')
    require(type(inserts) is int and 0 <= inserts < 2**64 - records, 'invalid append range')
    require(sum((seconds is not None, bool(inserts), bool(verify))) == 1, 'select one stage mode')
    require(profile in ('A', 'M0') and (profile == 'A' or seconds is not None), 'invalid timed profile')
    require(Path(label).name == label and label not in ('', '.', '..'), 'invalid stage label')
    if seconds is not None:
        require(type(seconds) is int and seconds > 0, 'invalid stage duration')
    output = Path(output)
    require(output.is_absolute(), 'stage output must be absolute')
    properties(base)  # Refuse ambiguous duplicate overrides before rewriting.
    args = []
    i = 0
    while i < len(base):
        arg = base[i]
        if arg in ('-load', '-run'):
            i += 1
            continue
        if arg == '-p' and base[i + 1].startswith(('phase.', 'growth.')):
            i += 2
            continue
        args.append(arg)
        i += 1
    updates = dict(recordcount=str(records), readmodifywriteproportion='0', scanproportion='0')
    if inserts:
        updates.update(operationcount='0', readproportion='0', updateproportion='0',
                       insertproportion='1', **{'growth.records': str(inserts),
                       'growth.output': str(output / (label + '-growth.jsonl'))})
    elif verify:
        updates.update(operationcount='10000', readproportion='1', updateproportion='0',
                       insertproportion='0', requestdistribution='uniform')
    else:
        updates.update(readproportion='0.5', updateproportion='0.5' if profile == 'A' else '0.3',
                       scanproportion='0' if profile == 'A' else '0.1',
                       readmodifywriteproportion='0' if profile == 'A' else '0.1', insertproportion='0',
                       **{'phase.resume': 'true', 'phase.schedule': profile + ':' + str(seconds * 1000),
                          'phase.insert_budget': '0', 'phase.output': str(output / (label + '-phases.jsonl'))})
    for i, arg in enumerate(args):
        if arg == '-p':
            key = args[i + 1].split('=', 1)[0]
            if key in updates:
                args[i + 1] = key + '=' + updates.pop(key)
    for key, value in updates.items():
        args.extend(('-p', key + '=' + value))
    args.append('-run')
    return args


def timed_progress(row):
    """Logical RMW is one operation but two engine calls. Live snapshots may race."""
    slot = row['slots'][1]
    calls = {k: v['count'] for k, v in slot['calls'].items()}
    logical = {k: v['count'] for k, v in slot['logical'].items()}
    require(not any(v for counts in (calls, logical) for k, v in counts.items() if 'FAILED' in k),
            'native operation failed')
    count = sum(logical.values())
    return dict(operations=count, elapsed_seconds=row['elapsed_us'] / 1e6,
                ops_per_second=count * 1e6 / max(1, row['elapsed_us']),
                calls=calls, logical=logical, engine_calls=sum(calls.values()))


class GrowthProgress:
    """Incremental, constant-state reader; ignore only an incomplete live tail."""
    def __init__(self, records, inserts, clients):
        self.records, self.inserts, self.clients = records, inserts, clients
        self.config = None
        self.complete = None
        self.completed = self.elapsed_us = self.offset = 0

    def read(self, path, *, final=False):
        path = Path(path)
        if not path.exists():
            require(not final, 'missing growth output')
            return None
        require(path.stat().st_size >= self.offset, 'growth output was truncated')
        with path.open('rb') as stream:
            stream.seek(self.offset)
            while True:
                start = stream.tell()
                line = stream.readline()
                if not line:
                    break
                if not line.endswith(b'\n'):
                    require(not final, 'incomplete growth output at process exit')
                    break
                row = json.loads(line)
                require(self.complete is None, 'growth output after completion')
                event = row.get('event')
                if event == 'growth_config':
                    require(self.config is None and start == 0, 'duplicate growth configuration')
                    require(row.get('records_before') == self.records and
                            row.get('insert_count') == self.inserts and
                            row.get('clients') == self.clients, 'growth configuration differs')
                    self.config = row
                elif event in ('growth_sample', 'growth_complete'):
                    require(self.config is not None, 'growth progress before configuration')
                    count, elapsed = row.get('completed'), row.get('elapsed_us')
                    require(type(count) is int and self.completed <= count <= self.inserts,
                            'invalid growth completion count')
                    require(type(elapsed) is int and self.elapsed_us <= elapsed,
                            'invalid growth elapsed time')
                    self.completed, self.elapsed_us = count, elapsed
                    if event == 'growth_complete':
                        require(row.get('valid') is True and count == self.inserts and
                                row.get('records_after') == self.records + self.inserts,
                                'native growth did not complete the assigned keyspace')
                        require(type(row.get('cleanup_us')) is int and row['cleanup_us'] >= 0,
                                'invalid growth cleanup time')
                        self.complete = row
                else:
                    raise RuntimeError('unknown growth event: ' + str(event))
                self.offset = stream.tell()
        if final:
            require(self.complete is not None, 'growth process exited without valid completion')
        if self.config is None:
            return None
        return dict(event='growth_complete' if self.complete else 'growth_sample',
                    operations=self.completed, elapsed_seconds=self.elapsed_us / 1e6,
                    ops_per_second=self.completed * 1e6 / max(1, self.elapsed_us),
                    calls={'INSERT': self.completed})


def capacity_decision(storage, records, target):
    """Existing source+output+observed-overhead policy; no pool-size change."""
    require(type(records) is int and type(target) is int and 0 < records < target,
            'invalid scale targets')
    for key in ('allocated_bytes', 'peak_allocated_bytes', 'usable_bytes'):
        require(type(storage.get(key)) is int and storage[key] > 0, 'missing storage measurement: ' + key)
    require(storage['allocated_bytes'] <= storage['peak_allocated_bytes'] <= storage['usable_bytes'],
            'inconsistent storage measurements')
    projected = (storage['allocated_bytes'] * target + records - 1) // records
    overhead = storage['peak_allocated_bytes'] - storage['allocated_bytes']
    required = 2 * projected + overhead
    return dict(target_records=target, basis_records=records, projected_live_bytes=projected,
                source_plus_output_and_observed_overhead_bytes=required,
                usable_bytes=storage['usable_bytes'], fits_conservative_compaction_bound=required <= storage['usable_bytes'])


def run_campaign(run_stage, save_decision, remaining_seconds, *, records=1_000_000_000,
                 first_target=5_000_000_000, final_target=10_000_000_000, hold_seconds=10800):
    """One ordered lifecycle. A failed stage raises before any following stage."""
    def enough(seconds):
        require(remaining_seconds() >= seconds, 'insufficient workload time remaining for next stage')
    enough(hold_seconds)
    run_stage(records, 'handoff-verify', verify=True)
    run_stage(records, 'a-1b', seconds=hold_seconds)
    enough(1)
    growth = run_stage(records, 'grow-5b', inserts=first_target - records)
    records = first_target
    decision = capacity_decision(growth['storage'], records, final_target)
    fit = decision['fits_conservative_compaction_bound']
    decision['action'] = 'grow_after_3h_at5b' if fit else 'continue_at5b_with_existing_capacity'
    save_decision(decision)
    if fit:
        enough(hold_seconds)
        run_stage(records, 'a-5b', seconds=hold_seconds)
        enough(1)
        run_stage(records, 'grow-10b', inserts=final_target - records)
        records = final_target
    remaining = math.floor(remaining_seconds())
    require(remaining > 0, 'growth exhausted workload time budget')
    run_stage(records, 'a-final-' + str(records // 1_000_000_000) + 'b', seconds=remaining)
    run_stage(records, 'final-reopen', verify=True)
    return records
