#!/usr/bin/env python3
"""Regenerate checked-in bindings using the versions in protocol.lock.json.

Install the Python build requirements into an isolated environment and the Go
generators into a separate tool directory before invoking this script.
"""
import argparse
import hashlib
import importlib.metadata
import json
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--go-tools', type=Path, required=True)
    args = parser.parse_args()
    lock = json.loads((HERE / 'protocol.lock.json').read_text())
    proto = HERE.parent / 'server/axiom.proto'
    assert hashlib.sha256(proto.read_bytes()).hexdigest() == lock['proto_sha256'], 'protocol changed; review its compatibility and update the lock'
    for name, version in lock['python_generators'].items():
        assert importlib.metadata.version(name) == version, name + ' version differs from lock'
    tools = args.go_tools.resolve()
    for name, version in lock['go_generators'].items():
        reported = subprocess.check_output([str(tools / name), '--version'], text=True).strip()
        assert reported in (name + ' ' + version, name + ' v' + version), reported
    with tempfile.TemporaryDirectory(prefix='.generate-', dir=HERE) as directory:
        out = Path(directory); py = out / 'python'; go = out / 'go'; py.mkdir(); go.mkdir()
        import grpc_tools.protoc
        module = lock['go_module'] + '/protocol'
        status = grpc_tools.protoc.main(['protoc', '-I' + str(proto.parent),
            '--python_out=' + str(py), '--grpc_python_out=' + str(py),
            '--plugin=protoc-gen-go=' + str(tools / 'protoc-gen-go'),
            '--plugin=protoc-gen-go-grpc=' + str(tools / 'protoc-gen-go-grpc'),
            '--go_out=' + str(go), '--go_opt=paths=source_relative', '--go_opt=Maxiom.proto=' + module,
            '--go-grpc_out=' + str(go), '--go-grpc_opt=paths=source_relative', '--go-grpc_opt=Maxiom.proto=' + module, str(proto)])
        assert status == 0
        generated = py / 'axiom_pb2_grpc.py'; text = generated.read_text()
        assert text.count('import axiom_pb2 as axiom__pb2') == 1
        generated.write_text(text.replace('import axiom_pb2 as axiom__pb2', 'from . import axiom_pb2 as axiom__pb2'))
        for source, target in ((py, HERE / 'python/axiom_client/_generated'), (go, HERE / 'go/protocol')):
            target.mkdir(parents=True, exist_ok=True)
            for file in source.iterdir():
                (target / file.name).write_bytes(file.read_bytes())

if __name__ == '__main__': main()
