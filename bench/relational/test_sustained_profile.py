#!/usr/bin/env python3
"""Check the real driver's duration opt-in without opening any database."""
import argparse
import copy
import json
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--plan', type=Path, required=True)
    args = parser.parse_args()
    base = json.loads(args.plan.read_text())
    mixed = json.loads(Path(base['mixed_profile']).read_text())
    profile = json.loads(Path(base['engine_profile']).read_text())
    with tempfile.TemporaryDirectory(prefix='axiom-duration-check-') as directory:
        root = Path(directory)
        def check(name, expected, mutate):
            plan, mix, engine = copy.deepcopy((base, mixed, profile))
            plan.pop('sustained_measurement_seconds', None)
            mix['measurement_seconds'] = 1800
            mutate(plan, mix, engine)
            plan['mixed_profile'] = str(root / 'mixed.json')
            plan['engine_profile'] = str(root / 'engine.json')
            for path, value in [('plan.json', plan), ('mixed.json', mix), ('engine.json', engine)]:
                (root / path).write_text(json.dumps(value))
            result = subprocess.run([str(args.binary.resolve()), str(root / 'plan.json'),
                                     'axiom', '--check-config'], capture_output=True, text=True, timeout=15)
            assert (result.returncode == 0) == expected, (name, result.stdout, result.stderr)
            if expected:
                row = json.loads(result.stdout.splitlines()[-1])
                assert row['mixed_profile'] == mix and row['axiom_effective'] == engine['engines']['axiom']
                assert row['sustained_measurement'] == ('sustained_measurement_seconds' in plan)
            print(name, 'PASS', flush=True)
        def sustained(plan, mix, engine):
            plan['sustained_measurement_seconds'] = mix['measurement_seconds'] = 10800
        check('ordinary-comparison', True, lambda p, m, e: None)
        check('explicit-three-hours', True, sustained)
        check('implicit-duration-drift', False, lambda p, m, e: m.update(measurement_seconds=10800))
        check('duration-disagreement', False, lambda p, m, e: p.update(sustained_measurement_seconds=10800))
        for value in (-1, 0, 1.5, '10800', True, 2**64 - 1):
            check('invalid-duration-' + str(value), False,
                  lambda p, m, e, value=value: (p.update(sustained_measurement_seconds=value),
                                               m.update(measurement_seconds=value)))
        for name, change in [('callers', lambda p, m, e: m.update(transaction_callers=95)),
                             ('warmup', lambda p, m, e: m.update(warmup_seconds=599)),
                             ('loaders', lambda p, m, e: p.update(loaders=15)),
                             ('mix', lambda p, m, e: m['weights'].update(payment=44)),
                             ('memory', lambda p, m, e: e['engines']['axiom'].update(memtable_bytes=1)),
                             ('fixture', lambda p, m, e: p.update(profile='correctness-fixture'))]:
            check('sustained-rejects-' + name, False,
                  lambda p, m, e, change=change: (sustained(p, m, e), change(p, m, e)))


if __name__ == '__main__':
    main()
