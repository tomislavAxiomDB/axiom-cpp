#!/usr/bin/env python3
"""Explicit original synchronous TX adapter; frozen binary and native protocol."""
import signal
import sys

sys.dont_write_bytecode = True
from frozen import Q, R, S, load

sys.path.insert(0, str(R))
sys.path.insert(0, str(S))


def prepared_runner():
    return load('v34_followup_tx_runner', Q / 'run_tx.py', [
        ('FOLLOWUPS = pathlib.Path(__file__).resolve().parent',
         'FOLLOWUPS = pathlib.Path(' + repr(str(S)) + ')', 1),
        ('axiom-ycsb-eval-relational-durable-v32.service',
         'axiom-ycsb-eval-relational-durable-both-2x-v34.service', 1),
        ('from followup_guards import validate_tx_plan, validate_tx_predecessors, verify_sources',
         'from followup_guards_v34 import validate_tx_plan, validate_tx_predecessors, verify_sources', 1),
        ("validator = pathlib.Path(manifest['snapshot']) / 'bench/workloads/validate_relational_mixed.py'",
         'validator = pathlib.Path(' + repr(str(S / 'validate_tx_output.py')) + ')', 1)])


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    prepared_runner().main()
