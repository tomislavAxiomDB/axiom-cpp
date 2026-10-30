"""Private InnoDB runtime using the exact MariaDB package from the MyRocks arm."""
import json
from myrocks_runtime import MyRocksRuntime
from innodb_profile import verify


class InnoDBRuntime(MyRocksRuntime):
    engine_name = 'innodb'
    options = ['--skip-networking', '--default-storage-engine=InnoDB',
               '--innodb-flush-log-at-trx-commit=1', '--transaction-isolation=REPEATABLE-READ']

    def capture_settings(self, variables):
        engines = self.sql('SHOW ENGINES')
        assert any(row[0] == 'InnoDB' and row[1] == 'DEFAULT' for row in engines)
        assert not any(row[0] == 'ROCKSDB' and row[1] in ('YES','DEFAULT') for row in engines)
        settings = {'variables': variables, 'engines': engines}
        (self.packet/f'innodb-settings-{len(self.identities)}.json').write_text(json.dumps(settings,indent=2)+'\n')
        assert self.profile, 'InnoDB requires its explicit resource profile'
        verify(self.profile, settings)
        return settings
