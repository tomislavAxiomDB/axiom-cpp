#!/usr/bin/env python3
"""v37 build, A only, both memtable settings x4 plus a 69614 MiB dedicated page-cache floor."""
import signal
import sys

sys.dont_write_bytecode = True
from frozen import B, R, S, load

sys.path.insert(0, str(B))
sys.path.insert(0, str(R))
sys.path.insert(0, str(S))


def prepared_runner():
    import stage_guard
    samples = load('v36_4x_rssmatch-a_samples', R / 'verify_rolling_pressure_cache.py', [
        ('PIPELINE = 637534208', 'PIPELINE = 2550136832', 1),
        ('require(c["floor_bytes"] == 65536,', 'require(c["floor_bytes"] == 72995569664,', 1),
        ('require(c["slots"] == 16 + ', 'require(c["slots"] == 17821184 + ', 1),
        ('require(c["budget_mb"] == (65536 + ', 'require(c["budget_mb"] == (72995569664 + ', 1),
        ('.get("floor_bytes") == "65536"', '.get("floor_bytes") == "72995569664"', 1),
        ('obligatory_floor_bytes=65536,', 'obligatory_floor_bytes=72995569664,', 1)])
    runtime = load('v36_4x_rssmatch-a_runtime', R / 'rolling_pressure_ycsb_checks.py', [
        ('assert budget == 637534208', 'assert budget == 2550136832', 1),
        ("assert config['floor_bytes'] == '65536'", "assert config['floor_bytes'] == '72995569664'", 1),
        ("assert int(cache['floor_bytes']) == 65536", "assert int(cache['floor_bytes']) == 72995569664", 1),
        ("assert int(cache['slots']) == 16 + ", "assert int(cache['slots']) == 17821184 + ", 1)])
    runtime.verify_rolling_pressure_cache = samples
    lifecycle = load('v36_4x_rssmatch-a_lifecycle', R / 'run_ycsb_pipeline_profile_v32.py', [
        ("'preflight-sharing-constructor-v16.gdb'", repr(str(S / 'preflight-budget-4x-rssmatch-a.gdb')), 1),
        ("before = idle_catalog(); save(packet/'catalog-before.json', before)",
         "before = idle_catalog(); validate_initial_catalog(before); save(packet/'catalog-before.json', before)", 1)])
    lifecycle.validate_initial_catalog = stage_guard.validate_initial_catalog
    lifecycle.sharing_v16_common = runtime
    runner = load('v36_4x_rssmatch-a_runner', B / 'run_arm.py', [
        ('from validate_plan import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references',
         'from stage_guard import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references', 1),
        ('pipeline-profile-v32-full5b', 'pipeline-4x-rssmatch-a-v37', 4)])
    runner.lifecycle = lifecycle
    return runner


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    prepared_runner().main()
