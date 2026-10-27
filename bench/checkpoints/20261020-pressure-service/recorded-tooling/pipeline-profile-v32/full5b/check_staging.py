#!/usr/bin/env python3
"""Read-only plan/guard checks. Never imports or executes a benchmark runner."""
import ast
import copy
import json
from pathlib import Path
import sys
from unittest.mock import patch
sys.dont_write_bytecode = True
import validate_plan as guard

checks = []
for path in guard.P.glob('*.py'):
    ast.parse(path.read_text(), filename=str(path))
checks.append('Python syntax')
for name in guard.read(guard.P / 'plan.json')['order']:
    guard.validate_plan(name)
    checks.append(name + ': exact September command/environment/properties/counts plus authorized differences')

original_read = guard.read

def reject_plan(name, mutate, label):
    target = guard.P / name / 'plan.json'
    replacement = copy.deepcopy(original_read(target))
    mutate(replacement)
    with patch.object(guard, 'read', side_effect=lambda path: replacement if Path(path) == target else original_read(path)):
        try:
            guard.validate_plan(name)
        except AssertionError:
            checks.append(label)
        else:
            raise RuntimeError('accepted forbidden drift: ' + label)

reject_plan('a5b', lambda p: p['argv'].__setitem__(p['argv'].index('axiom.memtable_pipeline_budget_bytes=637534208'),
                                              'axiom.memtable_pipeline_budget_bytes=1275068416'), 'reject pipeline-budget drift')
reject_plan('b5b', lambda p: p['environment'].__setitem__('MALLOC_ARENA_MAX', '32'), 'reject allocator drift')
reject_plan('c5b', lambda p: p.__setitem__('operations', 1000000000), 'reject C operation-count drift')
reject_plan('d5b', lambda p: p['environment'].__setitem__('AXIOM_IO_SCHED_MODE', 'off'), 'reject scheduler drift')
reject_plan('e5b', lambda p: p['headroom'].__setitem__('minimum_free_bytes', 0), 'reject weakened capacity guard')
reject_plan('f5b', lambda p: p.__setitem__('workload', 'A'), 'reject mislabeled workload')

for name in guard.read(guard.P / 'plan.json')['order']:
    with patch.object(guard.prior, 'validate_tx_predecessors', side_effect=RuntimeError('unaccepted A/E')):
        try:
            guard.validate_arm_predecessor(name)
        except RuntimeError as error:
            assert str(error) == 'unaccepted A/E'
        else:
            raise RuntimeError('arm bypassed A/E acceptance: ' + name)
checks.append('all six arms refuse missing A/E acceptance before inspecting TX or previous arm')

with patch.object(guard.prior, 'validate_tx_predecessors'), patch.object(guard, 'read', side_effect=lambda path:
        {'state': 'PASS'} if Path(path) == guard.F / 'tx/run-status.json' else
        {'state': 'PENDING'} if Path(path) == guard.F / 'tx/acceptance.json' else original_read(path)):
    try:
        guard.validate_predecessor()
    except AssertionError as error:
        assert str(error) == 'original synchronous TX not accepted'
    else:
        raise RuntimeError('campaign bypassed TX acceptance')
checks.append('refuse unaccepted synchronous TX before touching device or benchmark')

inputs = guard.read(guard.P / 'derivation-inputs.json')
for name, expected in inputs['frozen_followup_files'].items():
    assert guard.digest(guard.F / name) == expected, 'followup packet changed during staging: ' + name
checks.append('frozen E/TX preparation files unchanged by staging')
assert guard.digest(guard.R / 'ycsb-pipeline-profile-v32/a5b/plan.json') == inputs['active_A_plan_sha256']
assert guard.digest(guard.R / 'ycsb-pipeline-profile-v32/plan.json') == inputs['active_A_series_sha256']
checks.append('active A plan/series unchanged by staging')

# Ignore only per-run paths/namespace when comparing earlier acceptance arms.
def semantic_command(plan):
    result = []
    skip = False
    for index, arg in enumerate(plan['argv']):
        if index and plan['argv'][index - 1] == '-P':
            result.append('<same workload.properties content>')
        elif arg.startswith(('axiom.dbpath=', 'axiom.routing_samples_path=', 'axiom.memory_samples_path=', 'axiom.storage_namespace=')):
            result.append(arg.partition('=')[0] + '=<per-run path>')
        else:
            result.append(arg)
    return result

for name, previous in [('a5b', guard.R / 'ycsb-pipeline-profile-v32/a5b'), ('e5b', guard.F / 'e5b')]:
    new = guard.read(guard.P / name / 'plan.json'); old = guard.read(previous / 'plan.json')
    assert semantic_command(new) == semantic_command(old)
    assert new['environment'] == old['environment'] and new['expected_configuration'] == old['expected_configuration']
    assert new['properties_sha256'] == old['properties_sha256']
    checks.append(name + ': preceding acceptance arm has the same binary/scale/command/configuration semantics')

print(json.dumps({'state': 'PASS', 'checks': checks, 'count': len(checks),
                  'scope': 'Read-only preparation checks; no benchmark, binary execution, device access, build, or readiness claim.'}, indent=2))
