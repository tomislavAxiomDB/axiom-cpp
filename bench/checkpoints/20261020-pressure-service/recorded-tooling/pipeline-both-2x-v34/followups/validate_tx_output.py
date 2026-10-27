#!/usr/bin/env python3
"""Bind the frozen durable TX validators to the two approved v34 capacities."""
import argparse
from contextlib import contextmanager
from copy import deepcopy
import hashlib
import importlib.util
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
SOURCE = ROOT / 'source-v32/bench/workloads'
BASELINE = ROOT / 'pipeline-profile-v32/followups/tx/snapshot_production_profile.json'
CAPACITIES = {'memtable_bytes': (637534208, 1275068416),
              'write_buffer_bytes': (11960320, 23920640)}


def bind_profile(candidate, baseline):
    """Accept exactly the approved two-field delta; never mutate either input."""
    expected = deepcopy(baseline)
    for field, (old, new) in CAPACITIES.items():
        if type(expected['engines']['axiom'][field]) is not int or expected['engines']['axiom'][field] != old:
            raise ValueError('unexpected baseline TX capacity: ' + field)
        expected['engines']['axiom'][field] = new
    # JSON spelling comparison also rejects bool/int or int/float substitutions.
    if json.dumps(candidate, sort_keys=True) != json.dumps(expected, sort_keys=True):
        raise ValueError('TX profile must contain exactly the two approved capacity changes')
    return deepcopy(candidate)


def _pinned_bytes(path, hashes):
    data = path.read_bytes()
    if hashes.get(str(path)) != hashlib.sha256(data).hexdigest():
        raise ValueError('frozen TX validator input hash mismatch: ' + str(path))
    return data


def _module(name, path, source):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    exec(compile(source, str(path), 'exec'), module.__dict__)
    return module


@contextmanager
def _bound_modules(modules):
    missing = object()
    saved = {name: sys.modules.get(name, missing) for name in modules}
    sys.modules.update(modules)
    try:
        yield
    finally:
        for name, module in saved.items():
            if module is missing:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = module


def validate_bound(output, candidate, hashes):
    """Read-only validation; this helper also permits synthetic diagnostic tests."""
    baseline = json.loads(_pinned_bytes(BASELINE, hashes))
    profile = bind_profile(candidate, baseline)
    names = ('snapshot_profile', 'validate_relational', 'validate_relational_mixed')
    sources = {name: _pinned_bytes(SOURCE / (name + '.py'), hashes) for name in names}
    _pinned_bytes(SOURCE / 'snapshot_production_profile.json', hashes)
    snapshot = _module('snapshot_profile', SOURCE / 'snapshot_profile.py', sources['snapshot_profile'])
    snapshot.PROFILE = profile
    snapshot.PROFILE_NAME = profile['profile']
    snapshot.PROFILE_PATH = HERE / 'tx/snapshot_production_profile.json'
    relational = _module('validate_relational', SOURCE / 'validate_relational.py', sources['validate_relational'])
    with _bound_modules({'snapshot_profile': snapshot, 'validate_relational': relational}):
        mixed = _module('validate_relational_mixed', SOURCE / 'validate_relational_mixed.py',
                        sources['validate_relational_mixed'])
        return mixed.validate(output, durable_transactions=True)


def validate(output, durable_transactions=False):
    if durable_transactions is not True:
        raise ValueError('v34 TX requires --durable-transactions')
    from followup_guards_v34 import validate_tx_plan
    validate_tx_plan()
    hashes = json.loads((HERE / 'derivation-inputs.json').read_text())['sha256']
    candidate = json.loads((HERE / 'tx/snapshot_production_profile.json').read_text())
    return validate_bound(output, candidate, hashes)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output')
    parser.add_argument('--durable-transactions', action='store_true', required=True)
    args = parser.parse_args(argv)
    print(json.dumps(validate(args.output, args.durable_transactions), sort_keys=True))


if __name__ == '__main__':
    main()
