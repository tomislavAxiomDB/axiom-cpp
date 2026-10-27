#!/usr/bin/env python3
"""Explicitly archive completed TX and retire its own namespace; no launch."""
import sys

sys.dont_write_bytecode = True
from frozen import Q, S, load

sys.path.insert(0, str(S))


def substitutions():
    return [
        ('import run_e as runner', 'from run_e import cleanup_lifecycle\nrunner = cleanup_lifecycle()', 1),
        ('from followup_guards import validate_tx_plan', 'from followup_guards_v34 import validate_tx_plan', 1),
        ("F=Path(__file__).resolve().parent;R=F.parent.parent;P=F/'tx';D='/dev/nvme2n1'",
         'F=Path(' + repr(str(S)) + ");R=F.parent.parent;P=F/'tx';D='/dev/nvme2n1'", 1),
        ('axiom-ycsb-eval-relational-durable-v32.service',
         'axiom-ycsb-eval-relational-durable-both-2x-v34.service', 1),
        ('axiom-durable-tx-v32.20261023', 'axiom-durable-tx-both-2x-v34.20261023', 1),
        ('relational-durable-v32-completed', 'relational-durable-both-2x-v34-completed', 1),
        ('relational-durable-v32-summary.json', 'relational-durable-both-2x-v34-summary.json', 1)]


if __name__ == '__main__':
    from followup_guards_v34 import verify_sources
    verify_sources()
    load('v34_followup_tx_finish', Q / 'finish_tx.py', substitutions())
