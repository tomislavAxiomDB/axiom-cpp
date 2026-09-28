#!/usr/bin/env python3
import mixgraph_inputs as reference
c = reference.c
RATES = reference.RATES
SCHEDULE = ','.join(['M1:1200000']*6)
SPLINTER_DISK_BYTES = 2199023255552


def configure(root):
    reference.configure(root)
    c.inputs.SCHEDULE = SCHEDULE
    axiom, rocks, splinter = c.inputs.axiom_runner, c.inputs.rocks_runner, c.inputs.splinter_runner
    def adjust(text, engine):
        text = c.inputs.replace_once(text, 'offered.workload_model=mixgraph-prefix',
            'offered.workload_model=mixgraph-growth-variable -p offered.value_lengths=long-tail-mean120')
        text = c.inputs.replace_once(text, '-p fieldlength=43', '-p fieldlength=120')
        text = c.inputs.replace_once(text, '--value-model mixgraph-prefix',
            '--value-model long-tail-mean120 --workload-model mixgraph-growth-variable')
        if engine == 'splinter':
            text = c.inputs.replace_once(text, 'capacity=1211180777472', f'capacity={SPLINTER_DISK_BYTES}')
            text = c.inputs.replace_once(text, 'splinterdb.disk_gb=1128', 'splinterdb.disk_gb=2048')
            text = c.inputs.replace_once(text, '--engine splinter',
                f'--engine splinter --splinter-disk-bytes {SPLINTER_DISK_BYTES}')
        return text
    c.inputs.axiom_runner = lambda: adjust(axiom(), 'axiom')
    c.inputs.rocks_runner = lambda r: adjust(rocks(r), 'rocks')
    c.inputs.splinter_runner = lambda: adjust(splinter(), 'splinter')
