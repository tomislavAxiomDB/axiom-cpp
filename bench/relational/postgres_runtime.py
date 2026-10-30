"""An isolated, Unix-socket-only PostgreSQL process owned by this test packet."""
import datetime
import json
import os
from pathlib import Path
import signal
import subprocess
import time

from compare_semantics import PostgresConnection, SqlError, pq_library


class PostgresRuntime:
    def __init__(self, root, packet, resource_profile=None):
        self.root, self.packet = Path(root).resolve(), Path(packet).resolve()
        self.binary = self.root / 'usr/lib/postgresql/18/bin'
        self.data = self.packet / 'postgres-db'
        self.socket = self.packet / 'socket'
        self.socket.mkdir(mode=0o700)
        self.environment = dict(os.environ, LD_LIBRARY_PATH=str(self.root / 'usr/lib/x86_64-linux-gnu'))
        self.connection = f'host={self.socket} port=5432 dbname=postgres user={os.environ.get("USER", "ubuntu")}'
        self.process = None
        self.identities = []
        self.log = None
        self.library = pq_library(self.root)
        self.resource_profile = resource_profile
        with (self.packet / 'initdb.log').open('w') as output:
            subprocess.run([str(self.binary / 'initdb'), '-D', str(self.data), '-L', str(self.root / 'usr/share/postgresql/18'),
                            '--no-locale', '--encoding=UTF8', '--auth-local=trust', '--auth-host=reject'],
                           env=self.environment, stdout=output, stderr=subprocess.STDOUT, check=True)

    def connect(self):
        return PostgresConnection(self.library, self.connection)

    def start(self):
        assert self.process is None or self.process.poll() is not None
        self.log = (self.packet / 'postgres.log').open('a')
        command = [str(self.binary / 'postgres'), '-D', str(self.data), '-k', str(self.socket), '-h', '', '-p', '5432']
        if self.resource_profile:
            for name, value in self.resource_profile['settings'].items():
                command += ['-c', f'{name}={value}']
        self.process = subprocess.Popen(command, env=self.environment, stdout=self.log, stderr=subprocess.STDOUT)
        ticks = int(Path('/proc', str(self.process.pid), 'stat').read_text().rsplit(')', 1)[1].split()[19])
        self.identities.append({'pid': self.process.pid, 'start_ticks': ticks, 'argv': command,
                                'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat()})
        (self.packet / 'postgres-identities.json').write_text(json.dumps(self.identities, indent=2) + '\n')
        for _ in range(300):
            if self.process.poll() is not None:
                raise RuntimeError('PostgreSQL exited during startup; inspect postgres.log')
            if (self.socket / '.s.PGSQL.5432').exists():
                try:
                    connection = self.connect()
                    settings = connection.execute('SELECT name,setting,unit,source FROM pg_settings ORDER BY name')
                    connection.close()
                    (self.packet / 'postgres-settings.json').write_text(json.dumps(settings, indent=2) + '\n')
                    if self.resource_profile:
                        actual = {row[0]: [row[1],row[2]] for row in settings}
                        for name, expected in self.resource_profile['expected'].items():
                            assert actual[name] == expected, f'PostgreSQL resource drift: {name}: {actual[name]} != {expected}'
                    return
                except SqlError:
                    pass
            time.sleep(0.1)
        raise RuntimeError('PostgreSQL startup did not complete in 30 seconds')

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            actual = int(Path('/proc', str(self.process.pid), 'stat').read_text().rsplit(')', 1)[1].split()[19])
            if actual != self.identities[-1]['start_ticks']:
                raise RuntimeError('Refusing PostgreSQL shutdown: PID identity changed')
            self.process.send_signal(signal.SIGINT)
            self.process.wait(timeout=60)
        if self.log is not None:
            self.log.close()
        if self.process is not None:
            self.identities[-1]['returncode'] = self.process.returncode
            (self.packet / 'postgres-identities.json').write_text(json.dumps(self.identities, indent=2) + '\n')
            if self.process.returncode != 0:
                raise RuntimeError(f'PostgreSQL shutdown returned {self.process.returncode}')
