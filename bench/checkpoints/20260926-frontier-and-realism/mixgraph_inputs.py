#!/usr/bin/env python3
"""One production-derived recipe, unchanged native engines and memory settings."""
import pathlib
import sys
HERE = pathlib.Path(__file__).resolve().parent
if not (HERE / 'offered_campaign.py').exists():
    sys.path.insert(0, str(HERE.parent / '20260926-offered-load'))
import offered_campaign as c

RATES = [100000, 200000, 350000, 500000, 350000, 200000]
SCHEDULE = ','.join(['M1:180000'] * len(RATES))


def configure(root):
    c.GRIDS = {'M1': RATES}
    c.configure(root, 'M1')
    axiom, rocks, splinter = c.inputs.axiom_runner, c.inputs.rocks_runner, c.inputs.splinter_runner
    def adjust(text, engine):
        text = c.inputs.replace_once(text, '-p offered.key_domain=initial',
            '-p offered.key_domain=initial -p offered.workload_model=mixgraph-prefix '
            '-p fieldlength=43 -p requestdistribution=uniform')
        return c.inputs.replace_once(text, '--engine ' + engine + ' --records',
            '--engine ' + engine + ' --value-model mixgraph-prefix --records')
    c.inputs.axiom_runner = lambda: adjust(axiom(), 'axiom')
    c.inputs.rocks_runner = lambda root: adjust(rocks(root), 'rocks')
    c.inputs.splinter_runner = lambda: adjust(splinter(), 'splinter')
