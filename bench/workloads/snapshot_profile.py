"""Recorded production configuration and side-effect-free native preflight."""
import hashlib
import json
import os
from pathlib import Path
import subprocess

PROFILE_PATH = Path(__file__).with_name('snapshot_production_profile.json')
PROFILE = json.loads(PROFILE_PATH.read_text())
PROFILE_NAME = PROFILE['profile']


def environment(engine='axiom'):
    # Reject inherited overrides instead of silently discarding configuration.
    expected = PROFILE['environment'][engine]
    for key, value in os.environ.items():
        if key.startswith('AXIOM_') or key in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX'):
            if expected.get(key) != value:
                raise RuntimeError(f'unapproved environment override: {key}')
    return {**os.environ, **expected, 'TMPDIR': '/mnt/nvme1'}


def check_config(config, engine, *, durable_transactions=False):
    if config.get('profile') != PROFILE_NAME:
        raise RuntimeError('representative launch requires the validated production profile')
    actual = config.get('engine_config', {})
    expected = dict(PROFILE['engines'][engine])
    if durable_transactions:
        if config.get('driver') != 'relational-mixed-v1':
            raise RuntimeError('durable transaction profile requires the mixed transaction driver')
        # Explicitly requested functional changes; every resource setting is
        # still checked against the recorded representative configuration.
        expected.update(wal='on', transaction_sync=True)
    differences = {key: {'expected': expected.get(key), 'actual': actual.get(key)}
                   for key in actual.keys() | expected.keys() if actual.get(key) != expected.get(key)}
    if differences:
        raise RuntimeError('effective configuration drift: ' + json.dumps(differences, sort_keys=True))
    for key, value in expected.items():
        if config.get(key) != value:
            raise RuntimeError(f'inconsistent effective configuration: {key}')
    if config.get('driver') == 'snapshot-reads-v4' and (
            config.get('read_callers') != 96 or config.get('read_seconds') != 60):
        raise RuntimeError('aggregate throughput requires 96 callers and 60-second read phases')


def preflight(command, engine, env):
    result = subprocess.run([*command, '--check-config', '1'], env=env, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    if len(rows) != 1 or rows[0].get('event') != 'config':
        raise RuntimeError('native preflight did not return exactly one configuration')
    check_config(rows[0], engine)
    return rows[0]


def verify_packet_profile(root, manifest):
    path = root / PROFILE_PATH.name
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if digest != manifest.get('production_profile_sha256') or path.read_bytes() != PROFILE_PATH.read_bytes():
        raise RuntimeError('qualification packet does not contain the recorded production profile')


def check_service(unit):
    for key, expected in PROFILE['service'].items():
        actual = subprocess.check_output(['systemctl', '--user', 'show', unit, '-p', key, '--value'], text=True).strip()
        if actual != expected:
            raise RuntimeError(f'unapproved service {key}: {actual}, expected {expected}')
