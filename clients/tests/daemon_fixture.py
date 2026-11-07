"""Shared SDK correctness fixture using the existing native fixture initializer.

This small directory-backed database is never a representative benchmark.
The caller supplies a fresh artifact directory on the artifact filesystem.
"""
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import time


class DaemonFixture:
    def __init__(self, root, daemon, initializer, openssl='openssl'):
        self.root = Path(root)
        self.root.mkdir(mode=0o700, parents=True, exist_ok=False)
        self.daemon = str(daemon)
        self.process = self.log = None
        self.starts = 0
        self.ca = self.root / 'ca.pem'
        ca_key = self.root / 'ca.key'
        self.run([openssl, 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
            '-nodes', '-days', '1', '-subj', '/CN=Axiom SDK fixture CA',
            '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign',
            '-keyout', str(ca_key), '-out', str(self.ca)])
        def certificate(name, san, usage):
            key, csr, cert, ext = (self.root / f'{name}.{suffix}' for suffix in ('key', 'csr', 'pem', 'ext'))
            ext.write_text(f'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage={usage}\nsubjectAltName={san}\n')
            self.run([openssl, 'req', '-new', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
                '-nodes', '-subj', f'/CN={name}', '-keyout', str(key), '-out', str(csr)])
            self.run([openssl, 'x509', '-req', '-in', str(csr), '-CA', str(self.ca), '-CAkey', str(ca_key),
                '-CAcreateserial', '-days', '1', '-extfile', str(ext), '-out', str(cert)])
            return cert, key
        cert, key = certificate('server', 'DNS:localhost,IP:127.0.0.1', 'serverAuth')
        self.client_cert, self.client_key = certificate('client-rw', 'DNS:client-rw', 'clientAuth')
        self.database = self.root / 'db'
        self.run([str(initializer), 'initialize', str(self.database)])
        self.identity = (self.database / 'IDENTITY').read_bytes()
        self.options = self.read_options()
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            self.address = f'127.0.0.1:{listener.getsockname()[1]}'
        # Same explicit correctness capacities as tests/test_server_integration.py.
        config = {
            'version': 2, 'database': str(self.database), 'listen': self.address,
            'tls': {'certificate': str(cert), 'private_key': str(key), 'client_ca': str(self.ca)},
            'principals': [{'identity': 'client-rw', 'admin': True, 'namespace_admin': True,
                            'namespaces': {'default': 'read_write'}}],
            'logging': {'sink': 'stderr', 'level': 'INFO', 'slow_operation_ms': 0},
            'sessions': {'max_sessions': 64, 'max_sessions_per_principal': 32,
                         'max_lifetime_ms': 60000, 'max_request_bytes': 65536},
            'transactions': {'max_transactions': 16, 'max_transactions_per_principal': 8,
                'max_transactions_per_session': 4, 'max_bytes': 262144, 'max_operations': 128,
                'max_idle_ms': 10000, 'max_lifetime_ms': 30000, 'max_lock_wait_ms': 100},
            'limits': {'max_active_calls': 4, 'max_request_bytes': 16384, 'max_response_bytes': 65536,
                'max_batch_operations': 32, 'max_scan_rows': 16, 'max_rpc_duration_ms': 1000,
                'max_lock_wait_ms': 100, 'grpc_threads': 8, 'grpc_memory_bytes': 16 << 20,
                'shutdown_grace_ms': 1000}}
        self.config = self.root / 'daemon.json'
        self.config.write_text(json.dumps(config))
        self.run([self.daemon, '--check-config', str(self.config)])

    def run(self, command):
        result = subprocess.run(command, capture_output=True, text=True, timeout=30)
        if result.returncode:
            raise RuntimeError(f'{command[0]} exited {result.returncode}\n{result.stdout}\n{result.stderr}')
        return result

    def read_options(self):
        path = self.database / (self.database / 'CURRENT_OPTIONS').read_text().strip()
        return json.loads(path.read_text())['options']

    def start(self):
        assert self.process is None
        self.starts += 1
        log_path = self.root / f'daemon-{self.starts}.log'
        self.log = log_path.open('x')
        self.process = subprocess.Popen([self.daemon, '--config', str(self.config)], stdout=self.log, stderr=self.log)
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            text = log_path.read_text(errors='replace')
            if self.process.poll() is not None:
                raise RuntimeError(f'daemon exited {self.process.returncode}\n{text}')
            if '"event":"ready"' in text:
                return
            time.sleep(0.02)
        raise RuntimeError(f'daemon readiness timeout; see {log_path}')

    def stop(self, *, crash=False):
        assert self.process is not None
        self.process.send_signal(signal.SIGKILL if crash else signal.SIGTERM)
        code = self.process.wait(timeout=30)
        self.log.close()
        self.process = self.log = None
        assert code == (-signal.SIGKILL if crash else 0), code

    def check_preserved(self):
        expected = dict(self.options, create_if_missing=False, error_if_exists=False)
        assert self.read_options() == expected
        assert (self.database / 'IDENTITY').read_bytes() == self.identity

    def close(self):
        if self.process is not None:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait(timeout=30)
            self.process = None
        if self.log is not None:
            self.log.close()
            self.log = None


def save_json(path, state):
    """Persist the client receipt before submission and before reporting success."""
    path = Path(path)
    tmp = path.with_suffix('.tmp')
    with tmp.open('w') as output:
        json.dump(state, output)
        output.flush()
        os.fsync(output.fileno())
    os.replace(tmp, path)
    fd = os.open(path.parent, os.O_DIRECTORY | os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)
