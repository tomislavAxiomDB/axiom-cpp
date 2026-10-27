#!/usr/bin/env python3
"""Read-only plan tests; never imports a runner or touches storage devices."""
import ast
import copy
import json
from pathlib import Path
import sys
from unittest.mock import patch

sys.dont_write_bytecode = True
import followup_guards as guards


def main():
    results = []
    for source in guards.P.glob('*.py'):
        ast.parse(source.read_text())
    guards.validate_plan()
    guards.validate_tx_plan()
    results.append({'check': 'exact inherited plans and Python syntax', 'state': 'PASS'})
    original_read = guards.read
    def reject(label, path, mutate, validate):
        value = copy.deepcopy(original_read(path))
        mutate(value)
        def altered(candidate):
            return value if Path(candidate) == path else original_read(candidate)
        with patch.object(guards, 'read', altered):
            try:
                validate()
            except RuntimeError as error:
                results.append({'check': label, 'state': 'PASS', 'rejection': str(error)})
            else:
                raise RuntimeError('configuration drift was accepted: ' + label)
    e = guards.E / 'plan.json'
    tx = guards.TX / 'plan.json'
    def change_property(plan, key, value):
        index = next(i for i, arg in enumerate(plan['argv']) if arg.startswith(key + '='))
        plan['argv'][index] = key + '=' + value
    for key, value in [('recordcount', '1000000000'), ('operationcount', '100000000'),
                       ('loadthreadcount', '20'), ('axiom.memtable_pipeline_budget_bytes', '716308480'),
                       ('axiom.page_cache_share_pipeline', 'false'), ('axiom.disable_wal', 'false'),
                       ('axiom.trlmap_governor_fpr', '0.025')]:
        reject('E rejects ' + key, e, lambda value_dict, key=key, value=value: change_property(value_dict, key, value), guards.validate_plan)
    reject('E rejects scheduler drift', e,
           lambda value: value['environment'].update(AXIOM_IO_SCHED_MODE='off'), guards.validate_plan)
    for key, value in [('--durability', 'off'), ('--writers', '20'), ('--seconds', '600'),
                       ('--target-records', '10000000')]:
        def change_option(plan, key=key, value=value):
            plan['argv'][plan['argv'].index(key) + 1] = value
        reject('TX rejects ' + key, tx, change_option, guards.validate_tx_plan)
    reject('TX rejects allocator environment drift', tx,
           lambda value: value['environment'].update(MALLOC_ARENA_MAX='8'), guards.validate_tx_plan)
    original_bytes = Path.read_bytes
    with patch.object(Path, 'read_bytes', lambda path: b'{}' if path == guards.TX / 'relational_mixed_profile.json' else original_bytes(path)):
        try:
            guards.validate_tx_plan()
        except RuntimeError as error:
            results.append({'check': 'TX rejects changed mixed profile bytes', 'state': 'PASS', 'rejection': str(error)})
        else:
            raise RuntimeError('TX mixed profile drift was accepted')
    # A is running while this packet is staged. Prove the predecessor gate
    # refuses that state; do not acquire the benchmark lock or invoke a build.
    if original_read(guards.A / 'run-status.json')['state'] != 'PASS':
        try:
            guards.validate_predecessor()
        except RuntimeError as error:
            results.append({'check': 'incomplete A blocks E and TX', 'state': 'PASS', 'rejection': str(error)})
        else:
            raise RuntimeError('unfinished predecessor was accepted')
    before = original_read(guards.P / 'derivation-inputs.json')
    guards.require(guards.digest(guards.A / 'plan.json') == before['active_A_plan_sha256'], 'active A plan changed during staging')
    guards.require(guards.digest(guards.A.parent / 'plan.json') == before['active_A_series_sha256'], 'active A series changed during staging')
    report = {'state': 'PASS', 'scope': 'Read-only plan/guard tests; no engine builds, benchmarks, device access or launches.',
              'checks': results, 'active_A_plan_and_series_unchanged': True}
    (guards.P / 'stage-validation.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({'state': 'PASS', 'checks': len(results)}))


if __name__ == '__main__':
    main()
