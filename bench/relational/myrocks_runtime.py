"""Private socket-only MariaDB/MyRocks runtime with explicit profile verification."""
import datetime
import configparser
import json
import os
from pathlib import Path
import signal
import subprocess
import time


class MyRocksRuntime:
    # Only location, transport, engine selection, and the required durability and
    # isolation contract are explicit. Never inherit the host's option files.
    engine_name = "myrocks"
    options = ['--skip-networking', '--plugin-load-add=ha_rocksdb.so',
               '--rocksdb-flush-log-at-trx-commit=1', '--transaction-isolation=REPEATABLE-READ']

    def __init__(self, root, packet, environment=None, profile=None):
        self.root, self.packet = Path(root).resolve(), Path(packet).resolve()
        self.base = self.root / 'usr'
        self.data = self.packet / (self.engine_name+'-db')
        self.socket_dir = self.packet / 'socket'
        self.socket_dir.mkdir(mode=0o700)
        self.socket = self.socket_dir / 'mysql.sock'
        assert len(str(self.socket).encode()) < 108, 'Unix socket path too long'
        self.environment = dict(environment or os.environ)
        self.environment['LD_LIBRARY_PATH'] = str(self.base / 'lib/x86_64-linux-gnu')
        self.profile = profile
        self.server_environment = dict(self.environment)
        if profile:
            self.server_environment.update(profile['server_environment'])
        self.process, self.log, self.identities = None, None, []
        with (self.packet / 'initdb.log').open('w') as log:
            subprocess.run([str(self.base / 'bin/mariadb-install-db'), '--no-defaults',
                f'--basedir={self.base}', f'--datadir={self.data}', '--auth-root-authentication-method=normal',
                '--skip-test-db'], env=self.server_environment, stdout=log, stderr=subprocess.STDOUT, check=True)

    def sql(self, statement, database=None):
        command = [str(self.base / 'bin/mariadb'), '--no-defaults', '--protocol=socket',
                   f'--socket={self.socket}', '--user=root', '--batch', '--raw', '--skip-column-names']
        if database:
            command.append(database)
        result = subprocess.run(command, input=statement, text=True, capture_output=True, env=self.environment)
        if result.returncode:
            raise RuntimeError(f'MariaDB SQL failed: {result.stderr.strip()}')
        return [line.split('\t') for line in result.stdout.splitlines()]

    def start(self):
        assert self.process is None or self.process.poll() is not None
        self.log = (self.packet / (self.engine_name+'.log')).open('a')
        command = [str(self.base / 'sbin/mariadbd'), '--no-defaults', f'--basedir={self.base}',
                   f'--datadir={self.data}', f'--plugin-dir={self.base / "lib/mysql/plugin"}',
                   f'--lc-messages-dir={self.base / "share/mariadb"}', f'--socket={self.socket}',
                   f'--pid-file={self.packet / "server.pid"}'] + self.options + (self.profile['options'] if self.profile else [])
        self.process = subprocess.Popen(command, env=self.server_environment, stdout=self.log, stderr=subprocess.STDOUT)
        ticks = int(Path('/proc', str(self.process.pid), 'stat').read_text().rsplit(')', 1)[1].split()[19])
        self.identities.append({'pid': self.process.pid, 'start_ticks': ticks, 'argv': command,
            'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat()})
        self.save_identities()
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise RuntimeError('MariaDB exited during startup; inspect engine log')
            if self.socket.exists():
                try:
                    variables = dict(self.sql('SHOW GLOBAL VARIABLES'))
                    settings = self.capture_settings(variables)
                    if self.profile:
                        mappings = Path('/proc',str(self.process.pid),'maps').read_text()
                        assert self.profile['server_environment']['LD_PRELOAD'] in mappings, 'Server allocator was not loaded'
                        (self.packet / f'{self.engine_name}-maps-{len(self.identities)}.txt').write_text(mappings)
                    return settings
                except RuntimeError:
                    pass
            time.sleep(0.1)
        raise RuntimeError('MariaDB startup did not complete in 60 seconds')

    def capture_settings(self, variables):
        assert variables['rocksdb_flush_log_at_trx_commit'] == '1'
        assert variables['tx_isolation'] == 'REPEATABLE-READ'
        engines = self.sql('SHOW ENGINES')
        assert any(r[0] == 'ROCKSDB' and r[1] in ('YES', 'DEFAULT') for r in engines)
        settings = {'variables': variables, 'engines': engines,
            'cf_options': self.sql('SELECT * FROM information_schema.ROCKSDB_CF_OPTIONS ORDER BY CF_NAME,OPTION_TYPE')}
        native_file = max((self.data/'#rocksdb').glob('OPTIONS-*'), key=lambda p:int(p.name.split('-')[1]))
        native = configparser.ConfigParser(interpolation=None)
        native.read(native_file)
        settings['native_options'] = {section:dict(native[section]) for section in native.sections()}
        (self.packet/f'myrocks-native-options-{len(self.identities)}.txt').write_text(native_file.read_text())
        (self.packet / f'myrocks-settings-{len(self.identities)}.json').write_text(json.dumps(settings, indent=2)+'\n')
        if self.profile:
            from myrocks_profile import verify
            verify(self.profile, settings)
        return settings

    def save_identities(self):
        (self.packet / (self.engine_name+'-identities.json')).write_text(json.dumps(self.identities, indent=2)+'\n')

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            ticks = int(Path('/proc', str(self.process.pid), 'stat').read_text().rsplit(')', 1)[1].split()[19])
            assert ticks == self.identities[-1]['start_ticks'], 'Refusing shutdown: MariaDB PID identity changed'
            self.process.send_signal(signal.SIGTERM)
            self.process.wait(timeout=60)
        if self.log:
            self.log.close()
        if self.process:
            self.identities[-1]['returncode'] = self.process.returncode
            self.save_identities()
            assert self.process.returncode == 0, f'MariaDB exited {self.process.returncode}'
