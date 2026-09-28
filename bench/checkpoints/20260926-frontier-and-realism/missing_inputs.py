#!/usr/bin/env python3
"""Query-only missing fraction; keep load, engines, memory and rate grid fixed."""
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE / 'offered_campaign.py').exists():
    sys.path.insert(0, str(HERE.parent / '20260926-offered-load'))
import offered_campaign as c

PERCENTAGES = (10, 50)


def configure(root, percent):
    assert percent in PERCENTAGES
    c.configure(root, 'C')
    axiom, rocks, splinter = c.inputs.axiom_runner, c.inputs.rocks_runner, c.inputs.splinter_runner
    def adjust(text, engine):
        text = c.inputs.replace_once(text, '-p offered.key_domain=initial',
            '-p offered.key_domain=initial -p offered.missing_get_percent=' + str(percent))
        return c.inputs.replace_once(text, '--engine ' + engine + ' --records',
            '--engine ' + engine + ' --missing-get-percent ' + str(percent) + ' --records')
    c.inputs.axiom_runner = lambda: adjust(axiom(), 'axiom')
    c.inputs.rocks_runner = lambda root: adjust(rocks(root), 'rocks')
    c.inputs.splinter_runner = lambda: adjust(splinter(), 'splinter')
