#!/usr/bin/env python3
"""Run a qualified snapshot candidate in a new pool child, reusing the completed control."""
import json
from pathlib import Path
import subprocess
import sys

import run_semantic_comparison as lifecycle
from snapshot_profile import PROFILE, PROFILE_PATH, environment, preflight, verify_packet_profile
from validate_snapshot_reads import validate


def verify_packet(root):
    manifest = json.loads((root / 'manifest.json').read_text())
    lifecycle.require(manifest['qualification']['state'] == 'PASS', 'qualification incomplete')
    for name, expected in manifest['files'].items():
        path = root / name
        lifecycle.require(path.resolve().is_relative_to(root) and path.is_file() and
                          lifecycle.digest(path) == expected, 'frozen packet changed: ' + name)
    for name, expected in manifest['dynamic_libraries'].items():
        lifecycle.require(lifecycle.digest(Path(name)) == expected, 'linked library changed: ' + name)
    lifecycle.require((root / PROFILE_PATH.name).read_bytes() == PROFILE_PATH.read_bytes(), 'profile drift')
    spec = json.loads((root / 'experiment.json').read_text())
    lifecycle.require(spec['workload'] == 'snapshot-namespace', 'wrong workload')
    lifecycle.require(spec['retained_pool']['capacity_bytes'] == PROFILE['raw_capacity_bytes'], 'pool capacity drift')
    command = spec['commands']['axiom']
    lifecycle.require(command[0] == str(root / 'axiom-snapshot-namespace-reads') and
                      len(command[1:]) % 2 == 0, 'unbound binary or malformed options')
    args = dict(zip(command[1::2], command[2::2]))
    lifecycle.require(len(args) * 2 == len(command[1:]), 'duplicate native option')
    child = Path(args['--db'])
    lifecycle.require(child.parent == Path(spec['retained_pool']['logical_root']) and
                      child.name == root.name + '-snapshot', 'snapshot must use its own child namespace')
    lifecycle.require(args.get('--profile-lock') == str(root / PROFILE_PATH.name), 'profile path not frozen')
    actual = preflight(command, 'axiom', environment('axiom'))
    lifecycle.require(actual == json.loads((root / 'axiom-expected-config.json').read_text()), 'native configuration drift')
    return spec, {'axiom': actual}


def retained_control(baseline, spec, configs):
    receipt = baseline / 'comparison.json'
    lifecycle.require(json.loads(receipt.read_text())['state'] == 'PASS', 'snapshot control incomplete')
    packet = baseline / 'rocksdb'
    manifest = json.loads((packet / 'manifest.json').read_text())
    verify_packet_profile(packet, manifest)
    lifecycle.require(lifecycle.digest(packet / 'rocksdb-snapshot-reads') == manifest['binary_sha256'],
                      'control binary changed')
    output = packet / 'representative/output.jsonl'
    expected = json.loads((packet / 'representative/expected.json').read_text())
    checked = validate(output, expected)
    rows = [json.loads(line) for line in output.read_text().splitlines()]
    prior = next(row for row in rows if row['event'] == 'config')
    for key in ('driver', 'records', 'queries', 'writers', 'read_callers', 'read_seconds',
                'churn_stride', 'validation_keys', 'key_bytes', 'value_bytes',
                'read_measurement', 'read_query_partition', 'scan_latency_includes_model_check'):
        lifecycle.require(prior[key] == configs['axiom'][key], 'control workload differs: ' + key)
    lifecycle.require(Path(spec['retained_pool']['logical_root']) == baseline / 'axiom/representative/db',
                      'retained root identity differs')
    return {'packet': str(baseline), 'receipt': str(receipt), 'receipt_sha256': lifecycle.digest(receipt),
            'output': str(output), 'output_sha256': lifecycle.digest(output), 'validation': checked, 'rerun': False}


def capacity(root):
    spec = json.loads((root / 'experiment.json').read_text())
    lifecycle.identity_idle(spec)
    pool = spec['retained_pool']
    raw = json.loads(subprocess.check_output(['sudo', '-n', sys.executable,
        str(root / 'read_pool_headroom.py'), pool['device'], str(pool['physical_bytes']),
        str(pool['capacity_bytes'])], text=True))
    required = spec['raw_headroom']['required_bytes']
    filesystem = lifecycle.capacity(root)
    return {'ready': filesystem['ready'] and raw['free_bytes'] >= required,
            'filesystem': filesystem, 'raw': raw, 'raw_required_bytes': required,
            'basis': spec['raw_headroom']['basis']}


def validate_candidate(path):
    expected = json.loads(path.with_name('axiom-expected-config.json').read_text())
    return validate(path, expected)


if __name__ == '__main__':
    lifecycle.main(packet_verifier=verify_packet, control_verifier=retained_control,
                   result_validator=validate_candidate, capacity_verifier=capacity,
                   require_retained_control=True)
