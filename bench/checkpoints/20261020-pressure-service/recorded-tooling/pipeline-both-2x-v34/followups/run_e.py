#!/usr/bin/env python3
"""Explicit E adapter; reuse the qualified lifecycle and exact 2x checks."""
import signal
import sys

sys.dont_write_bytecode = True
from frozen import B, R, S, load

sys.path.insert(0, str(B))
sys.path.insert(0, str(R))
sys.path.insert(0, str(S))


def cleanup_lifecycle():
    samples = load('v34_followup_samples', R / 'verify_rolling_pressure_cache.py', [
        ('PIPELINE = 637534208', 'PIPELINE = 1275068416', 1)])
    runtime = load('v34_followup_runtime', R / 'rolling_pressure_ycsb_checks.py', [
        ('assert budget == 637534208', 'assert budget == 1275068416', 1)])
    runtime.verify_rolling_pressure_cache = samples
    lifecycle = load('v34_followup_lifecycle', R / 'run_ycsb_pipeline_profile_v32.py', [
        ("'preflight-sharing-constructor-v16.gdb'", repr(str(S / 'preflight-budget-2x.gdb')), 1)])
    lifecycle.sharing_v16_common = runtime
    from catalog_guard import make_idle_catalog
    lifecycle.idle_catalog = make_idle_catalog(lifecycle.observe.catalog)
    return lifecycle


def prepared_runner():
    lifecycle = cleanup_lifecycle()
    runner = load('v34_followup_e_runner', B / 'run_arm.py', [
        ('from validate_plan import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references',
         'from followup_guards_v34 import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references', 1),
        ('pipeline-profile-v32-full5b', 'pipeline-both-2x-v34', 4)])
    runner.lifecycle = lifecycle
    return runner


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    prepared_runner().main()
