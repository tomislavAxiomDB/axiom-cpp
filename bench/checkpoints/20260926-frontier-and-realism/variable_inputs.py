#!/usr/bin/env python3
"""Equal-mean values; original cache, pipeline, native engines and request grid."""
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE / 'offered_campaign.py').exists():
    sys.path.insert(0, str(HERE.parent / '20260926-offered-load'))
import offered_campaign as c

MODELS = ('uniform-mean120', 'long-tail-mean120')


def configure(root, profile, model):
    assert model in MODELS and profile in c.GRIDS
    c.configure(root, profile)
    axiom, rocks, splinter = c.inputs.axiom_runner, c.inputs.rocks_runner, c.inputs.splinter_runner
    def adjust(text, engine):
        text = c.inputs.replace_once(text, '-p offered.key_domain=initial',
                                     '-p offered.key_domain=initial -p offered.value_lengths=' + model)
        return c.inputs.replace_once(text, '--engine ' + engine + ' --records',
                                     '--engine ' + engine + ' --value-model ' + model + ' --records')
    c.inputs.axiom_runner = lambda: adjust(axiom(), 'axiom')
    c.inputs.rocks_runner = lambda r: adjust(rocks(r), 'rocks')
    c.inputs.splinter_runner = lambda: adjust(splinter(), 'splinter')
