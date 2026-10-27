#!/usr/bin/env python3
"""One explicitly selected candidate A; no automatic successor or build."""
import signal
import sys

sys.dont_write_bytecode = True
from frozen import B, R, S, load

sys.path.insert(0, str(B))
sys.path.insert(0, str(R))
sys.path.insert(0, str(S))


def prepared_runner():
    import stage_guard
    lifecycle = load('v35_lifecycle', R / 'run_ycsb_pipeline_profile_v32.py', [
        ("'preflight-sharing-constructor-v16.gdb'", repr(str(S / 'preflight-original-1x.gdb')), 1),
        ("before = idle_catalog(); save(packet/'catalog-before.json', before)",
         "before = idle_catalog(); validate_initial_catalog(before); save(packet/'catalog-before.json', before)", 1)])
    lifecycle.validate_initial_catalog = stage_guard.validate_initial_catalog
    runner = load('v35_runner', B / 'run_arm.py', [
        ('from validate_plan import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references',
         'from stage_guard import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references', 1),
        ('pipeline-profile-v32-full5b', 'handle-cost-v35', 4)])
    runner.lifecycle = lifecycle
    return runner


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    prepared_runner().main()
