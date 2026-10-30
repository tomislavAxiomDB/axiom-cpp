import datetime, json, os, shutil, subprocess
from pathlib import Path

out = Path(__file__).resolve().parent
scratch = Path('/mnt/nvme1') / out.name
assert not (out / 'revision-pending.json').exists(), 'code review refinement pending before benchmark'
assert json.loads((out / 'qualification-status.json').read_text())['state'] == 'PASS'
assert os.environ.get('MALLOC_ARENA_MAX') == '16'
state = {'state': 'RUNNING', 'pid': os.getpid(),
         'start_ticks': int(Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19]),
         'invocation_id': os.environ.get('INVOCATION_ID')}
def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    (out / 'qualification-orders-status.json').write_text(json.dumps(state, indent=2) + '\n')
try:
    command = ['/usr/bin/python3', str(out / 'source/bench/relational/compare_orders.py'),
               '--packet', str(scratch / 'orders-fixture'),
               '--binary', str(scratch / 'build-performance/order_comparison'),
               '--postgres-root', '/mnt/nvme1/axiom-relational-layer.20261027/dependencies/sysroot',
               '--engine-profile', '/mnt/ebs-archive/axiom-relational-layer.20261027/profiles/snapshot_production_profile.json']
    state['argv'] = command; save()
    with (out / 'orders-fixture.stdout').open('w') as stdout, (out / 'orders-fixture.stderr').open('w') as stderr:
        state['returncode'] = subprocess.call(command, stdout=stdout, stderr=stderr)
    assert state['returncode'] == 0, 'order-operation comparison failed'
    result = json.loads((scratch / 'orders-fixture/result.json').read_text())
    assert result['state'] == 'PASS'
    dest = out / 'qualification/orders-fixture'; dest.mkdir(parents=True)
    for file in (scratch / 'orders-fixture').iterdir():
        if file.is_file(): shutil.copy2(file, dest / file.name)
    state['state'] = 'PASS'
except BaseException as error:
    state['state'] = 'FAIL'; state['error'] = str(error); raise
finally: save()
