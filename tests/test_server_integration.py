#!/usr/bin/env python3
"""Real mTLS daemon contract/restart test. Small directory fixture, never raw storage."""
import argparse
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import ssl
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--client', required=True)
    parser.add_argument('--openssl', required=True)
    args = parser.parse_args()
    os.umask(0o077)
    root = Path(tempfile.mkdtemp(prefix='axiom-server-test-'))
    process = None
    log = None
    success = False
    try:
        def run(command, expected=0):
            result = subprocess.run(command, capture_output=True, text=True, timeout=30)
            if result.returncode != expected:
                raise RuntimeError(f'{command[0]} {command[1:]} exited {result.returncode}\n{result.stdout}\n{result.stderr}')
            return result

        ca_key, ca = root / 'ca.key', root / 'ca.pem'
        run([args.openssl, 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
             '-nodes', '-days', '1', '-subj', '/CN=Axiom integration fixture CA',
             '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign',
             '-keyout', str(ca_key), '-out', str(ca)])

        def certificate(name, san, usage, issuer=None):
            issuer_cert, issuer_key = issuer or (ca, ca_key)
            key, csr, cert, ext = (root / f'{name}.{suffix}' for suffix in ('key', 'csr', 'pem', 'ext'))
            ext.write_text(f'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage={usage}\nsubjectAltName={san}\n')
            run([args.openssl, 'req', '-new', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
                 '-nodes', '-subj', f'/CN={name}', '-keyout', str(key), '-out', str(csr)])
            run([args.openssl, 'x509', '-req', '-in', str(csr), '-CA', str(issuer_cert), '-CAkey', str(issuer_key),
                 '-CAcreateserial', '-days', '1', '-extfile', str(ext), '-out', str(cert)])
            return str(cert), str(key)

        server_cert, server_key = certificate('server', 'DNS:localhost,IP:127.0.0.1', 'serverAuth')
        rw = certificate('client-rw', 'DNS:client-rw', 'clientAuth')
        ro = certificate('client-ro', 'DNS:client-ro', 'clientAuth')
        observer = certificate('client-observer', 'DNS:client-observer', 'clientAuth')
        other = certificate('client-other', 'DNS:client-other', 'clientAuth')
        denied = certificate('client-denied', 'DNS:client-denied', 'clientAuth')
        ambiguous = certificate('client-ambiguous', 'DNS:client-rw,DNS:client-ro', 'clientAuth')
        # A trusted cert with only CN must not inherit a principal's grants.
        cn_key, cn_csr, cn_cert = (root / f'cn-only.{suffix}' for suffix in ('key', 'csr', 'pem'))
        run([args.openssl, 'req', '-new', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
             '-subj', '/CN=client-rw', '-keyout', str(cn_key), '-out', str(cn_csr)])
        run([args.openssl, 'x509', '-req', '-in', str(cn_csr), '-CA', str(ca), '-CAkey', str(ca_key),
             '-CAcreateserial', '-days', '1', '-out', str(cn_cert)])
        run([args.client, 'inprocess', str(root / 'inprocess')])
        database = root / 'db'
        run([args.client, 'initialize', str(database)])
        options_pointer = (database / 'CURRENT_OPTIONS').read_bytes()
        options_file = database / options_pointer.decode().strip()
        recorded_options = json.loads(options_file.read_text())['options']
        identity = (database / 'IDENTITY').read_bytes()
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            port = listener.getsockname()[1]
        address = f'127.0.0.1:{port}'
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            metrics_port = listener.getsockname()[1]
        config = {
            'version': 2, 'database': str(database), 'listen': address,
            'tls': {'certificate': server_cert, 'private_key': server_key, 'client_ca': str(ca)},
            'principals': [
                {'identity': 'client-rw', 'admin': True, 'namespace_admin': True, 'namespaces': {'default': 'read_write'}},
                {'identity': 'client-ro', 'admin': False, 'namespaces': {'default': 'read'}},
                {'identity': 'client-other', 'admin': False, 'namespaces': {'default': 'read_write'}},
                {'identity': 'client-observer', 'admin': True, 'namespaces': {}},
            ],
            'metrics_http': {'listen': f'127.0.0.1:{metrics_port}', 'worker_threads': 2,
                             'max_connections': 4, 'max_header_bytes': 4096, 'max_response_bytes': 65536,
                             'request_duration_ms': 1000},
            'logging': {'sink': 'stderr', 'level': 'INFO', 'slow_operation_ms': 0},
            'sessions': {'max_sessions': 64, 'max_sessions_per_principal': 32,
                         'max_lifetime_ms': 60000, 'max_request_bytes': 65536},
            'transactions': {'max_transactions': 16, 'max_transactions_per_principal': 8,
                             'max_transactions_per_session': 4, 'max_bytes': 262144, 'max_operations': 128,
                             'max_idle_ms': 10000, 'max_lifetime_ms': 30000, 'max_lock_wait_ms': 100},
            # Correctness fixture capacities. These are not deployment defaults.
            'limits': {'max_active_calls': 4, 'max_request_bytes': 16384, 'max_response_bytes': 65536,
                       'max_batch_operations': 32, 'max_scan_rows': 16, 'max_rpc_duration_ms': 1000,
                       'max_lock_wait_ms': 100, 'grpc_threads': 8, 'grpc_memory_bytes': 16 << 20,
                       'shutdown_grace_ms': 1000},
        }
        config_path = root / 'daemon.json'
        config_path.write_text(json.dumps(config))
        run([args.daemon, '--check-config', str(config_path)])
        starts = 0

        def start():
            nonlocal process, log, starts
            starts += 1
            log_path = root / f'daemon-{starts}.log'
            log = log_path.open('w')
            process = subprocess.Popen([args.daemon, '--config', str(config_path)], stdout=log, stderr=log)
            diagnostic_path = Path(config['logging']['path']) if config['logging']['sink'] == 'file' else log_path
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                text = diagnostic_path.read_text(errors='replace') if diagnostic_path.exists() else ''
                if process.poll() is not None:
                    raise RuntimeError(f'daemon startup failed: {process.returncode}\n{text}\n{log_path.read_text(errors="replace")}')
                if '"event":"ready"' in text:
                    return
                time.sleep(0.02)
            raise RuntimeError(f'daemon did not become ready\n{log_path.read_text(errors="replace")}')

        def stop(sig, expected):
            nonlocal process, log
            process.send_signal(sig)
            code = process.wait(timeout=30)
            log.close()
            process = None
            log = None
            if code != expected:
                raise RuntimeError(f'daemon exit {code}, expected {expected}')

        def client(mode, credentials=rw):
            return run([args.client, mode, address, str(ca), *credentials])

        start()
        # A competing daemon must fail before reopening/mutating the DB.
        competitor = subprocess.run([args.daemon, '--config', str(config_path)], capture_output=True, text=True, timeout=15)
        if competitor.returncode == 0 or 'database directory is locked' not in competitor.stderr:
            raise RuntimeError(f'competing daemon was not rejected by directory lock\n{competitor.stderr}')
        def metrics_socket(credentials=rw):
            context = ssl.create_default_context(cafile=str(ca))
            if credentials:
                context.load_cert_chain(*credentials)
            return context.wrap_socket(socket.create_connection(('127.0.0.1', metrics_port), timeout=3),
                                       server_hostname='localhost')

        def scrape(credentials=rw, request=b'GET /metrics HTTP/1.1\r\nHost: localhost\r\n\r\n'):
            with metrics_socket(credentials) as connection:
                connection.sendall(request)
                response = bytearray()
                while True:
                    block = connection.recv(65536)
                    if not block:
                        break
                    response.extend(block)
                    if len(response) > 66048:
                        raise RuntimeError('HTTPS exporter exceeded response bound')
            head, body = bytes(response).split(b'\r\n\r\n', 1)
            code = int(head.split(b' ', 2)[1])
            fields = [line.split(b':', 1) for line in head.split(b'\r\n')[1:]]
            lengths = [value.strip() for name, value in fields if name.lower() == b'content-length']
            connections = [value.strip().lower() for name, value in fields if name.lower() == b'connection']
            if len(lengths) != 1 or not lengths[0].isdigit() or int(lengths[0]) != len(body) or connections != [b'close']:
                raise RuntimeError('HTTPS exporter sent incomplete or ambiguous response framing')
            return code, head, body

        def check_metrics():
            code, head, body = scrape()
            if code != 200 or b'version=0.0.4' not in head or b'axiom_server_sessions ' not in body or b'axiom_runs{' not in body:
                raise RuntimeError('HTTPS exporter did not return engine and server metrics')
            samples = dict(line.rsplit(b' ', 1) for line in body.splitlines() if line and not line.startswith(b'#'))
            if samples.get(b'axiom_server_logger_errors_total') != b'0':
                raise RuntimeError('shared logger failures are missing or nonzero')
            for key in (
                b'axiom_server_operation_duration_seconds_bucket{command="Put",le="+Inf"}',
                b'axiom_server_operation_duration_seconds_count{command="TransactionWrite"}',
                b'axiom_server_transport_failures_total{command="Get"}',
                b'axiom_server_engine_failures_total{command="TransactionWrite"}',
            ):
                if int(samples.get(key, b'0')) <= 0:
                    raise RuntimeError('HTTPS exporter lost command latency or failure accounting')
            for credentials in (ro, other, denied, ambiguous, (str(cn_cert), str(cn_key))):
                if scrape(credentials)[0] != 403:
                    raise RuntimeError('HTTPS exporter accepted a non-administrator certificate')
            try:
                scrape(None)
                raise RuntimeError('HTTPS exporter accepted an anonymous peer')
            except (ssl.SSLError, ConnectionError):
                pass
            for request, expected in (
                (b'GET /unknown HTTP/1.1\r\nHost: localhost\r\n\r\n', 404),
                (b'GET /metrics HTTP/1.1\r\nHost: localhost\r\nHost: duplicate\r\n\r\n', 400),
                (b'GET /metrics HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n', 400),
                (b'GET /metrics HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n\r\nx', 400),
                ((b'GET /metrics HTTP/1.1\r\nHost: localhost\r\nX-Large: ').ljust(4096, b'x'), 431),
            ):
                if scrape(request=request)[0] != expected:
                    raise RuntimeError('HTTPS exporter accepted ambiguous or excessive HTTP input')
            # A stalled TLS handshake occupies only its bounded worker. A
            # concurrent scrape must complete and the idle connection expires.
            with socket.create_connection(('127.0.0.1', metrics_port), timeout=3) as stalled:
                started = time.monotonic()
                if scrape()[0] != 200:
                    raise RuntimeError('idle handshake blocked independent metrics work')
                if stalled.recv(1) != b'' or time.monotonic() - started > 2.5:
                    raise RuntimeError('HTTPS handshake did not honor its server deadline')
            # Fill both workers and the two pending slots. An extra peer must
            # be refused; queued handshakes inherit the accept-time deadline.
            held = []
            try:
                started = time.monotonic()
                for _ in range(4):
                    held.append(socket.create_connection(('127.0.0.1', metrics_port), timeout=3))
                with socket.create_connection(('127.0.0.1', metrics_port), timeout=0.5) as overflow:
                    if overflow.recv(1) != b'':
                        raise RuntimeError('HTTPS exporter admitted beyond its connection cap')
                for connection in held:
                    if connection.recv(1) != b'':
                        raise RuntimeError('idle queued TLS peer returned unexpected bytes')
                if time.monotonic() - started > 1.7:
                    raise RuntimeError('queued HTTPS requests restarted their deadlines')
            finally:
                for connection in held:
                    connection.close()
            with metrics_socket() as stalled:
                started = time.monotonic()
                stalled.sendall(b'GET /metrics HTTP/1.1\r\nHost: localhost\r\n')
                if stalled.recv(1) != b'' or time.monotonic() - started > 2.5:
                    raise RuntimeError('HTTPS partial request did not honor its server deadline')

        client('exercise')
        check_metrics()
        retry_file = str(root / 'retry-request.pb')
        txn_file = str(root / 'transaction-request.pb')
        namespace_file = str(root / 'namespace-request.pb')
        run([args.client, 'namespacewrite', address, str(ca), *rw, namespace_file])
        run([args.client, 'foreignnamespace', address, str(ca), *other, namespace_file])
        run([args.client, 'retrywrite', address, str(ca), *rw, retry_file])
        run([args.client, 'foreignretry', address, str(ca), *other, retry_file])
        run([args.client, 'txnwrite', address, str(ca), *rw, txn_file])
        run([args.client, 'foreigntxn', address, str(ca), *other, txn_file])
        client('readonly', ro)
        client('observer', observer)
        client('denied', denied)
        client('denied', ambiguous)
        client('denied', (str(cn_cert), str(cn_key)))
        run([args.client, 'anonymous-drain', address, str(ca)])
        run([args.client, 'anonymous', address, str(ca)])
        stop(signal.SIGTERM, 0)
        start()
        client('verify')
        run([args.client, 'namespaceread', address, str(ca), *rw, namespace_file])
        if scrape()[0] != 200:
            raise RuntimeError('HTTPS exporter failed after restart')
        run([args.client, 'retryread', address, str(ca), *rw, retry_file])
        run([args.client, 'txnread', address, str(ca), *rw, txn_file])
        client('crashwrite')
        stop(signal.SIGKILL, -signal.SIGKILL)
        start()
        client('verifycrash')
        run([args.client, 'namespaceread', address, str(ca), *rw, namespace_file])
        run([args.client, 'retryread', address, str(ca), *rw, retry_file])
        run([args.client, 'txnread', address, str(ca), *rw, txn_file])
        stop(signal.SIGINT, 0)
        records = [json.loads(line) for line in (root / 'daemon-1.log').read_text().splitlines() if line.startswith('{')]
        slow = [record for record in records if record.get('event') == 'slow_operation']
        if not any(record['command'] == 'Put' and not record['transport_failure'] for record in slow):
            raise RuntimeError('successful write was absent from zero-threshold slow log')
        if not any(record['transport_failure'] for record in slow):
            raise RuntimeError('failed transport was absent from slow log')
        expected = {'time_unix_ms', 'component', 'level', 'event', 'command', 'elapsed_ns', 'transport_failure', 'engine_failure'}
        if any(set(record) != expected for record in slow):
            raise RuntimeError('slow operation log contains unexpected request fields')

        # An explicit OS file sink stays outside DB storage. Check-config must
        # not create it or its ownership file. This restart verifies real engine
        # and server records share that sink, and graceful stop flushes it.
        diagnostic_path = root / 'server.jsonl'
        config['logging'] = {'sink': 'file', 'level': 'INFO', 'slow_operation_ms': 0,
                             'path': str(diagnostic_path), 'max_file_bytes': 65536, 'max_files': 3}
        config_path.write_text(json.dumps(config))
        run([args.daemon, '--check-config', str(config_path)])
        if diagnostic_path.exists() or Path(str(diagnostic_path) + '.lock').exists():
            raise RuntimeError('check-config created log storage')
        start()
        client('verifycrash')
        if scrape()[0] != 200:
            raise RuntimeError('file logger restart changed metrics availability')
        # Reload uses the same process, database and sink. Invalid candidates
        # must leave the last accepted settings active.
        reload_pid = process.pid

        def log_records():
            result = []
            for path in (diagnostic_path, root / 'server.jsonl.1', root / 'server.jsonl.2'):
                if path.exists():
                    result.extend(json.loads(line) for line in path.read_text().splitlines())
            return result

        def event_count(event):
            return sum(record.get('event') == event for record in log_records())

        def reload_logging(candidate, event='logging_reloaded'):
            before = event_count(event)
            replacement = config_path.with_suffix('.next')
            replacement.write_text(candidate if isinstance(candidate, str) else json.dumps(candidate))
            replacement.replace(config_path)
            process.send_signal(signal.SIGHUP)
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                if process.poll() is not None or process.pid != reload_pid:
                    raise RuntimeError('logging reload stopped or replaced the daemon')
                if event_count(event) > before:
                    return
                time.sleep(0.02)
            raise RuntimeError(f'logging reload did not emit {event}')

        config['logging']['level'] = 'DEBUG'
        config['logging']['slow_operation_ms'] = None
        reload_logging(config)
        before = event_count('slow_operation')
        client('verifycrash')
        if event_count('slow_operation') != before:
            raise RuntimeError('disabled slow log still emitted request records')
        rejected = json.loads(json.dumps(config))
        rejected['limits']['grpc_threads'] += 1
        rejected['logging']['slow_operation_ms'] = 0
        reload_logging(rejected, 'logging_reload_rejected')
        reload_logging('{', 'logging_reload_rejected')
        client('verifycrash')
        if event_count('slow_operation') != before or scrape()[0] != 200:
            raise RuntimeError('rejected reload changed active logging or request handling')
        config['logging']['level'] = 'INFO'
        config['logging']['slow_operation_ms'] = 0
        reload_logging(config)
        client('verifycrash')
        if event_count('slow_operation') <= before:
            raise RuntimeError('re-enabled slow log did not record requests')
        stop(signal.SIGTERM, 0)
        records = []
        for path in (diagnostic_path, root / 'server.jsonl.1', root / 'server.jsonl.2'):
            if path.exists():
                if path.stat().st_size > 65536:
                    raise RuntimeError('daemon log exceeded configured file capacity')
                records.extend(json.loads(line) for line in path.read_text().splitlines())
        if not any(record.get('event') == 'stopped' for record in records) or not any(
                record.get('component') != 'axiomd' and 'message' in record for record in records):
            raise RuntimeError('file sink lost lifecycle or engine records')

        # Documented certificate replacement uses a planned restart. Replace
        # server identity and the client issuer while retaining the same named
        # principal, database identity, sessions and durable operation receipts.
        replacement_cert, replacement_key = certificate(
            'replacement-server', 'DNS:localhost,IP:127.0.0.1', 'serverAuth')
        replacement_ca, replacement_ca_key = root / 'replacement-ca.pem', root / 'replacement-ca.key'
        run([args.openssl, 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
             '-nodes', '-days', '1', '-subj', '/CN=Axiom replacement fixture CA',
             '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign',
             '-keyout', str(replacement_ca_key), '-out', str(replacement_ca)])
        replacement_rw = certificate('replacement-client', 'DNS:client-rw', 'clientAuth',
                                     (replacement_ca, replacement_ca_key))
        config['tls'] = {'certificate': replacement_cert, 'private_key': replacement_key,
                         'client_ca': str(replacement_ca)}
        config['logging']['path'] = str(root / 'replacement-server.jsonl')
        config_path.write_text(json.dumps(config))
        run([args.daemon, '--check-config', str(config_path)])
        start()
        client('verifycrash', replacement_rw)
        run([args.client, 'retryread', address, str(ca), *replacement_rw, retry_file])
        run([args.client, 'txnread', address, str(ca), *replacement_rw, txn_file])
        run([args.client, 'namespaceread', address, str(ca), *replacement_rw, namespace_file])
        if scrape(credentials=replacement_rw)[0] != 200:
            raise RuntimeError('replacement client could not read metrics')
        old_client = subprocess.run([args.client, 'verifycrash', address, str(ca), *rw],
                                    capture_output=True, text=True, timeout=15)
        if old_client.returncode == 0:
            raise RuntimeError('old client issuer remained accepted after replacement restart')
        stop(signal.SIGTERM, 0)
        final_file = database / (database / 'CURRENT_OPTIONS').read_text().strip()
        final_options = json.loads(final_file.read_text())['options']
        # The facade persists open-mode flags; existing-only startup intentionally
        # changes these two flags, never any engine tuning or data identity.
        recorded_options['create_if_missing'] = False
        recorded_options['error_if_exists'] = False
        if final_options != recorded_options or (database / 'IDENTITY').read_bytes() != identity:
            raise RuntimeError('daemon changed engine configuration or database identity')
        print('PASS mTLS/RBAC, native RPC contract, limits, exclusive daemon, graceful shutdown, sync crash recovery, preserved options')
        success = True
    finally:
        if process is not None and process.poll() is None:
            process.kill()
            process.wait(timeout=30)
        if log is not None:
            log.close()
        if success:
            shutil.rmtree(root)
        else:
            print(f'FAILED integration fixture retained at {root}', flush=True)
            for path in sorted(root.glob('daemon-*.log')):
                print(f'{path}:\n{path.read_text(errors="replace")[-16000:]}', flush=True)


if __name__ == '__main__':
    main()
