"""Hash-pinned reuse of inherited tooling; never edits its sources."""
import hashlib
import json
from pathlib import Path
import types

S = Path(__file__).resolve().parent
P34 = S.parent
R = P34.parent
B = R / 'pipeline-profile-v32/full5b'
Q = R / 'pipeline-profile-v32/followups'


def read(path):
    return json.loads(Path(path).read_text())


def digest(path):
    value = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(block)
    return value.hexdigest()


def load(name, path, substitutions=()):
    path = Path(path)
    assert digest(path) == read(S / 'derivation-inputs.json')['sha256'][str(path)], str(path)
    source = path.read_text()
    for old, new, count in substitutions:
        assert source.count(old) == count, ('unexpected inherited shape', str(path), old)
        source = source.replace(old, new)
    module = types.ModuleType(name)
    module.__file__ = str(path)
    exec(compile(source, str(path), 'exec'), module.__dict__)
    return module
