#!/usr/bin/env python3
"""Run one ordered YCSB arm in a new child of the retained raw pool."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import stat
import subprocess
import sys
import tarfile
import time
import run_relational_durable_v22 as observe
import summarize_results
import waloff_v16_common as sharing_v16_common

R = Path(__file__).resolve().parent
SERIES = R / 'ycsb-durability-waloff-final'
PRESERVE = Path('/home/ubuntu/axiom-pressure-service-results.20261020')
DEVICE = '/dev/nvme2n1'

def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def save(path, data):
    observe.write_json(path, data)

def validate_stopped_wal_on_load(require_deleted=True):
    """Accept only the exact user-stopped predecessor, without relabeling it PASS."""
    packet = R/'ycsb-durability-final/a5b'
    stopped = json.loads((packet/'stop-receipt.json').read_text())
    assert stopped['state'] == 'STOPPED_AFTER_LOAD' and stopped['consumed'] is True
    assert stopped['stop_helper_returncode'] == 0
    assert stopped['request_utc'] == '2026-10-22T04:31:50Z'
    assert (stopped['controller_pid'], stopped['native_pid'], stopped['native_start_ticks']) == (1357460, 1357510, 305211673)
    assert stopped['unit'] == 'axiom-ycsb-eval-static-a5b-durability-final.service'
    assert stopped['tracked_status'] == str(packet/'tracked-service.status')
    result = json.loads((packet/'run-status.json').read_text())
    assert result['state'] == 'FAILED' and result['controller_pid'] == stopped['controller_pid']
    assert result['error'] == "InterruptedError('tracked service received signal 15')"
    assert result['started_utc'] < stopped['request_utc']
    for pid in (stopped['controller_pid'], stopped['native_pid']):
        assert not Path('/proc', str(pid)).exists(), 'stopped process still exists'
    assert subprocess.check_output(['systemctl','--user','show',stopped['unit'],
        '--property=MainPID','--value'],text=True).strip() == '0'
    summary = json.loads((packet/'summary.json').read_text())
    assert summary['state'] == 'STOPPED_INCOMPLETE'
    assert summary['load']['operations'] == 5000000000 and summary['workload']['state'] == 'STOPPED_INCOMPLETE'
    restored = json.loads((packet/'permission-restore-after-stop.json').read_text())
    assert restored['state'] == 'PASS' and restored['after'] == {'uid':0,'gid':6,'mode':'0o660'}
    receipt = json.loads((packet/'archive.json').read_text())
    assert receipt['state'] == 'VERIFIED' and digest(receipt['archive']) == receipt['sha256']
    if require_deleted:
        assert json.loads((packet/'deletion.json').read_text())['state'] == 'PASS'
        assert json.loads((packet/'cleanup-final.json').read_text())['permission_restore'] == 'PASS'

def append(path, **fields):
    with path.open('a') as out:
        for k,v in fields.items(): out.write(f'{k}={v}\n')

def run_native(packet, argv, env, prefix=''):
    log = packet / (prefix + 'run.log')
    started = time.monotonic()
    with log.open('w') as out, (packet / (prefix+'resources.jsonl')).open('w') as metrics:
        child = subprocess.Popen(argv, env=env, cwd=packet, stdout=out, stderr=subprocess.STDOUT)
        identity = observe.process_sample(child.pid)
        save(packet / (prefix+'native-identity.json'), {'native_pid':child.pid, 'native_start_ticks':identity['start_ticks']})
        next_sample = time.monotonic()
        while True:
            done, status, usage = os.wait4(child.pid, os.WNOHANG)
            if done:
                child.returncode = os.waitstatus_to_exitcode(status)
                break
            try:
                row = observe.process_sample(child.pid)
                assert row['start_ticks'] == identity['start_ticks']
                metrics.write(json.dumps(row, separators=(',',':')) + '\n'); metrics.flush()
            except (FileNotFoundError, ProcessLookupError, PermissionError): pass
            next_sample += 1
            time.sleep(max(0, next_sample-time.monotonic()))
    elapsed = time.monotonic() - started
    save(packet/(prefix+'native-result.json'), {'returncode':child.returncode,'elapsed_seconds':elapsed,
         'user_seconds':usage.ru_utime,'system_seconds':usage.ru_stime,'peak_rss_kib':usage.ru_maxrss,'collector':'os.wait4'})
    (packet/(prefix+'time.log')).write_text(f'Maximum resident set size (kbytes): {usage.ru_maxrss}\nExit status: {child.returncode}\n')
    assert child.returncode == 0, f'native exit {child.returncode}'

def check_counters(text):
    failures = re.findall(r'\[axiom-ycsb-read-failures\] not_found=(\d+) get_error=(\d+) decode_error=(\d+)', text)
    assert failures and all(x == ('0','0','0') for x in failures), failures
    assert not re.search(r'FATAL:|terminate called|Assertion .*failed|Segmentation fault', text)
    for line in text.splitlines():
        if line.startswith(('[axiom-scan] ', '[axiom-wal-sync] ')):
            values = dict(re.findall(r'(\w+)=([^ ]+)', line))
            for key in ('errors','decode_errors','pipeline_errors'):
                if key in values: assert int(values[key]) == 0, line

def idle_catalog():
    # The deletion helper has exited and synced, but kernel requests can still
    # be finishing. Retain the original no-inflight catalog guard and wait for
    # its prerequisite instead of assuming process exit makes it instantaneous.
    deadline = time.monotonic() + 30
    inflight = Path('/sys/class/block/nvme2n1/inflight')
    while inflight.read_text().split() != ['0', '0']:
        if time.monotonic() >= deadline:
            raise TimeoutError('device did not become idle before catalog verification')
        time.sleep(0.01)
    return observe.catalog()

def measured_and_reopen(plan, env, packet):
    argv = plan['argv']
    before = idle_catalog(); save(packet/'catalog-before.json', before)
    ns = plan['namespace']
    assert not any(n == ns or n.startswith(ns+'/') for n in before['nodes']), 'child already exists'
    assert before['info']['capacity_bytes'] == observe.CAPACITY
    free = observe.CAPACITY - before['info']['data_start_bytes'] - before['allocated_bytes']
    save(packet/'headroom-before.json', {'free_bytes':free, **plan['headroom']})
    assert free >= plan['headroom']['minimum_free_bytes'], 'insufficient raw pool headroom'
    # Constructor-entry stop happens before any child database file is created.
    with (packet/'preflight.log').open('w') as log:
        q = subprocess.run(['gdb','--batch','--nx','-x',str(R/'preflight-sharing-constructor-v16.gdb'),'--args',*argv],
                           env=env,cwd=packet,stdout=log,stderr=subprocess.STDOUT,timeout=60)
    text = (packet/'preflight.log').read_text()
    assert q.returncode == 0 and 'CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION' in text
    assert [l for l in text.splitlines() if l.startswith('AXIOM_CONFIG ')] == [plan['expected_configuration']]
    assert idle_catalog()['nodes'] == before['nodes'], 'preflight changed pool'
    (packet/'command.json').write_text(json.dumps(argv,indent=2)+'\n')
    (packet/'environment.json').write_text(json.dumps(plan['environment'],indent=2)+'\n')
    run_native(packet, argv, env)
    metrics = summarize_results.kv(packet)
    assert metrics['exit_status'] == 0 and not metrics['errors']
    assert metrics['phases']['load']['operations'] == plan['records']
    assert metrics['phases']['run']['operations'] == plan['operations']
    assert metrics['effective_configuration'] == plan['expected_configuration']
    text = (packet/'run.log').read_text(); check_counters(text)
    metrics['sharing_validation'] = sharing_v16_common.validate_runtime(plan['workload'].lower(),packet,metrics)
    counts = {k:int(v) for k,v in re.findall(r'\[(READ|UPDATE|INSERT|SCAN|READ-MODIFY-WRITE): Count=(\d+)',metrics['final_latency_line'])}
    expected = {'A':{'READ','UPDATE'},'B':{'READ','UPDATE'},'C':{'READ'},'D':{'READ','INSERT'},'E':{'SCAN','INSERT'},'F':{'READ','UPDATE'}}[plan['workload']]
    assert set(counts) == expected and all(v > 0 for v in counts.values()), counts
    if plan['workload'] == 'F':
        assert counts['READ'] == plan['operations'] and 0 < counts['UPDATE'] < counts['READ']
        metrics['logical_operation_counts'] = {'READ':counts['READ']-counts['UPDATE'],'READ-MODIFY-WRITE':counts['UPDATE']}
    else: assert sum(counts.values()) == plan['operations'], counts
    metrics.update(workload=plan['workload'],records=plan['records'],operation_counts=counts,
                   retained_allocated_bytes=before['allocated_bytes'],wal=plan['wal'],acknowledgement=plan['acknowledgement'])
    save(packet/'measurement.json',metrics)
    reopened = [a for a in argv if a != '-load']
    changes = {'operationcount':'10000','readproportion':'1','updateproportion':'0','insertproportion':'0',
               'scanproportion':'0','readmodifywriteproportion':'0','requestdistribution':'uniform'}
    reopened = [a.partition('=')[0]+'='+changes[a.partition('=')[0]] if '=' in a and a.partition('=')[0] in changes else a for a in reopened]
    run_native(packet, reopened, env, 'reopen-')
    text = (packet/'reopen-run.log').read_text(); check_counters(text)
    assert 'Run operations(ops): 10000' in text
    after = idle_catalog(); save(packet/'catalog-after.json',after)
    assert all(after['nodes'].get(k) == v for k,v in before['nodes'].items()), 'retained files changed'
    metrics.update(state='PASS',reopen='PASS',retained_files_unchanged=True)
    save(packet/'summary.json',metrics)
    return metrics

def archive_packet(packet, label):
    archive = PRESERVE / (label + '.tar.gz')
    assert not archive.exists(), 'archive already exists'
    with tarfile.open(archive, 'w:gz') as out:
        out.add(packet, arcname=packet.name)
    with tarfile.open(archive, 'r:gz') as src:
        for member in src.getmembers():
            if member.isfile():
                live = packet / Path(member.name).relative_to(packet.name)
                assert hashlib.sha256(src.extractfile(member).read()).hexdigest() == digest(live), member.name
    receipt = {'state':'VERIFIED','archive':str(archive),'sha256':digest(archive),'packet':str(packet)}
    save(packet/'archive.json',receipt)
    return receipt

def delete_child(namespace, logical_root, packet, env):
    assert json.loads((packet/'archive.json').read_text())['state'] == 'VERIFIED'
    receipt = json.loads((packet/'archive.json').read_text())
    assert digest(receipt['archive']) == receipt['sha256']
    summary = json.loads((packet/'summary.json').read_text())
    if summary['state'] != 'PASS' and packet == R/'ycsb-durability-final/a5b':
        validate_stopped_wal_on_load(require_deleted=False)
        assert namespace == 'axiom-ycsb-a5b-durable.20261022'
    elif summary['state'] != 'PASS':
        # This exact predecessor was stopped by the user, and its incomplete
        # evidence is archived. Do not turn that interruption into a PASS.
        assert packet == R/'relational-durable-v19' and summary['state'] == 'STOPPED_INCOMPLETE'
        stopped = json.loads((packet/'stop-receipt.json').read_text())
        assert stopped['state'] == 'STOPPED_INCOMPLETE' and stopped['consumed'] is True
        assert stopped['controller_pid'] == 1132215 and stopped['native_pid'] == 1132230
        assert stopped['stop_helper_returncode'] == 0 and receipt['run_state'] == 'STOPPED_INCOMPLETE'
        assert namespace == 'axiom-durable-tx-v19.20261021'
        assert subprocess.check_output(['systemctl','--user','show',
            'axiom-ycsb-eval-relational-durable-v19.service','--property=MainPID','--value'],text=True).strip() == '0'
    # Completed/stopped identities must be gone before deleting an archived child.
    completed = json.loads((packet/'run-status.json').read_text())
    unit = completed['unit']
    if packet.parent == R:
        assert subprocess.check_output(['systemctl','--user','show',unit,'--property=MainPID','--value'],text=True).strip() == '0'
    native = completed.get('native_pid')
    if native:
        identity = Path('/proc')/str(native)/'stat'
        assert not identity.exists() or int(identity.read_text().rsplit(')',1)[1].split()[19]) != completed['native_start_ticks']
    before = idle_catalog()
    nodes = before['nodes']
    selected = {k:v for k,v in nodes.items() if k == namespace or k.startswith(namespace+'/')}
    assert selected and nodes[namespace]['directory']
    manifest = {'confirm_namespace':namespace,'backing':DEVICE,'logical_root':logical_root,
                'capacity_bytes':observe.CAPACITY,'entries':[{'name':k,'directory':v['directory'],'bytes':v['size']}
                for k,v in selected.items()]}
    save(packet/'delete-manifest.json',manifest)
    helper = '/mnt/ebs-archive/axiom-durability-ycsb-final/namespace-delete'
    expected = json.loads((R/'benchmark-build-durability-final.json').read_text())['binaries'][helper]
    assert digest(helper) == expected
    with (packet/'delete.log').open('w') as out:
        q = subprocess.run([helper,'raw',DEVICE,logical_root,namespace,str(packet/'delete-manifest.json')],
                           env=env,stdout=out,stderr=subprocess.STDOUT)
    assert q.returncode == 0
    after = idle_catalog()
    assert not any(k == namespace or k.startswith(namespace+'/') for k in after['nodes'])
    assert all(after['nodes'].get(k) == v for k,v in nodes.items() if k not in selected)
    save(packet/'deletion.json',{'state':'PASS','namespace':namespace,'removed_entries':len(selected),
                                'other_files_unchanged':True,'archive':receipt})

def finish_prior_tx(env):
    # Retire only these archived experiment namespaces under the standing
    # database cleanup authorization; preserve the original F root.
    for version in ('v18','v19','v20','v21','v22'):
        packet = R/('relational-durable-' + version)
        if version != 'v19':
            assert json.loads((packet/'run-status.json').read_text())['state'] == 'PASS'
        else:
            assert json.loads((packet/'summary.json').read_text())['state'] == 'STOPPED_INCOMPLETE'
            assert (packet/'archive.json').exists()
        plan = json.loads((packet/'plan.json').read_text())
        db = Path(plan['argv'][plan['argv'].index('--db')+1])
        assert db.name == 'axiom-durable-tx-' + version + ('.20261022' if version in ('v21','v22') else '.20261021')
        if not (packet/'archive.json').exists(): archive_packet(packet,'relational-durable-' + version + '-completed')
        if not (packet/'deletion.json').exists(): delete_child(db.name,str(db.parent),packet,env)

def main():
    name = sys.argv[1]
    series = json.loads((SERIES/'plan.json').read_text())
    assert name in series['order']
    packet = SERIES/name
    plan = json.loads((packet/'plan.json').read_text())
    unit = f'axiom-ycsb-eval-static-{name}-durability-waloff-final.service'
    tracked = packet/'tracked-service.status'
    assert not tracked.exists(), 'tracked arm already exists'
    lock = open('/mnt/nvme1/.axiom-benchmark.lock','a')
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    append(tracked,state='RUNNING',unit=unit,service_pid=os.getpid(),started_utc=observe.utc(),
           result_dir=packet,service_scope='user')
    result = {'state':'RUNNING','unit':unit,'controller_pid':os.getpid(),'started_utc':observe.utc()}
    save(packet/'run-status.json',result)
    original = os.stat(DEVICE); permissions_changed = False
    try:
        assert json.loads((SERIES/'tx-review.json').read_text())['proceed_with_ordered_ycsb'] is True
        assert json.loads((R/'ycsb-namespace-checks-final/result.json').read_text())['state'] == 'PASS'
        position = series['order'].index(name)
        if position:
            prior = SERIES/series['order'][position-1]
            assert json.loads((prior/'run-status.json').read_text())['state'] == 'PASS'
            assert json.loads((prior/'deletion.json').read_text())['state'] == 'PASS'
        build = json.loads((R/'benchmark-build-durability-final.json').read_text())
        assert build['state'] == 'PASS' and digest(plan['argv'][0]) == build['binaries'][plan['argv'][0]]
        assert digest(plan['argv'][plan['argv'].index('-P')+1]) == plan['properties_sha256']
        assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip() == observe.SERIAL
        assert subprocess.run(['sudo','-n','fuser',DEVICE],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode == 1
        assert original.st_uid == 0 and stat.S_IMODE(original.st_mode) == 0o660
        env = {k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
        env.update(plan['environment']);env.update(TZ='UTC',LC_ALL='C',TMPDIR='/mnt/nvme1')
        subprocess.run(['sudo','-n','chown',str(os.getuid()),DEVICE],check=True);permissions_changed=True
        subprocess.run(['sudo','-n','chmod','600',DEVICE],check=True)
        if position == 0:
            validate_stopped_wal_on_load()
        metrics = measured_and_reopen(plan,env,packet)
        result['native_and_reopen']='PASS';save(packet/'run-status.json',result)
        archive_packet(packet,'kv-'+name+'-durability-waloff-final-completed')
        if name != 'f5b':
            logical_root = next(a.split('=',1)[1] for a in plan['argv'] if a.startswith('axiom.dbpath='))
            delete_child(plan['namespace'],logical_root,packet,env)
        result['state']='PASS'
        shutil.copy2(packet/'summary.json',PRESERVE/('kv-'+name+'-durability-waloff-final-summary.json'))
    except BaseException as error:
        result.update(state='FAILED',error=repr(error));raise
    finally:
        if permissions_changed:
            rc = subprocess.run(['sudo','-n','chown',f'{original.st_uid}:{original.st_gid}',DEVICE]).returncode
            rc |= subprocess.run(['sudo','-n','chmod',oct(stat.S_IMODE(original.st_mode))[2:],DEVICE]).returncode
            result['permission_restore']='PASS' if rc == 0 else 'FAILED'
            if rc: result['state']='FAILED'
        result['finished_utc']=observe.utc();save(packet/'run-status.json',result)
        save(PRESERVE/('kv-'+name+'-durability-waloff-final-controller-final.json'),result)
        append(tracked,state='EXITED' if result['state']=='PASS' else 'FAILED',
               exit=0 if result['state']=='PASS' else 1,finished_utc=observe.utc())

if __name__ == '__main__':
    def interrupted(signum,frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM,interrupted)
    main()
