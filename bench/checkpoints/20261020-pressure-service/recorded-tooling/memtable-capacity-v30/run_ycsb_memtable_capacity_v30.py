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
import memtable_capacity_v30_runtime_checks as sharing_v16_common
from validate_memtable_capacity_v30_plan import validate_plan, validate_predecessor

R = Path(__file__).resolve().parent
SERIES = R / 'ycsb-memtable-capacity-v30'
PRESERVE = Path('/home/ubuntu/axiom-pressure-service-results.20261020')
DEVICE = '/dev/nvme2n1'

def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def save(path, data):
    observe.write_json(path, data)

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
         'user_seconds':usage.ru_utime,'system_seconds':usage.ru_stime,'peak_rss_kib':usage.ru_maxrss,'collector':'os.wait4','minor_faults':usage.ru_minflt,'major_faults':usage.ru_majflt,'voluntary_context_switches':usage.ru_nvcsw,'involuntary_context_switches':usage.ru_nivcsw})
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
    prior = json.loads((R/'memtable-capacity-v30/preflight-attempt1/a5b/catalog-before.json').read_text())
    assert json.loads((packet/'catalog-before.json').read_text())['nodes'] == prior['nodes'] and before['allocated_bytes'] == prior['allocated_bytes'], 'pool changed after rejected constructor preflight'
    ns = plan['namespace']
    assert not any(n == ns or n.startswith(ns+'/') for n in before['nodes']), 'child already exists'
    assert before['info']['capacity_bytes'] == observe.CAPACITY
    free = observe.CAPACITY - before['info']['data_start_bytes'] - before['allocated_bytes']
    save(packet/'headroom-before.json', {'free_bytes':free, **plan['headroom']})
    assert free >= plan['headroom']['minimum_free_bytes'], 'insufficient raw pool headroom'
    # Constructor-entry stop happens before any child database file is created.
    with (packet/'preflight.log').open('w') as log:
        q = subprocess.run(['gdb','--batch','--nx','-x',str(R/'preflight-memtable-capacity-v30.gdb'),'--args',*argv],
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
    changes.update({'axiom.routing_samples_path':str(packet/'reopen-routing-samples.tsv'), 'axiom.memory_samples_path':str(packet/'reopen-memory-samples.tsv')})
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
    assert summary['state'] == 'PASS'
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

def main():
    name = sys.argv[1]
    series = json.loads((SERIES/'plan.json').read_text())
    assert name in series['order']
    packet = SERIES/name
    plan = validate_plan(name)
    unit = f'axiom-ycsb-eval-static-{name}-memtable-capacity-v30-r3.service'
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
        assert json.loads((R/'partition-result-alignment-v29/qualification-status.json').read_text())['state'] == 'PASS'
        assert json.loads((R/'memtable-capacity-v30/capacity-verification.json').read_text())['state'] == 'PASS'
        assert json.loads((R/'ycsb-namespace-checks-final/result.json').read_text())['state'] == 'PASS'
        position = series['order'].index(name)
        if position:
            prior = SERIES/series['order'][position-1]
            assert json.loads((prior/'run-status.json').read_text())['state'] == 'PASS'
            assert json.loads((prior/'deletion.json').read_text())['state'] == 'PASS'
        build = json.loads((R/'partition-result-alignment-v29/benchmark-build.json').read_text())
        manifest = json.loads(Path(build['source_manifest']).read_text())
        for source, sha in manifest['files'].items():
            if source.startswith(('src/', 'include/', 'bench/workloads/', 'third_party/YCSB-cpp/')):
                assert digest(Path(manifest['source'])/source) == sha, 'source changed: '+source
        if name == 'e5b':
            assert json.loads((SERIES/'a5b/acceptance.json').read_text())['state'] == 'ACCEPTED', 'A performance has not been accepted'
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
            validate_predecessor()
        metrics = measured_and_reopen(plan,env,packet)
        result['native_and_reopen']='PASS';save(packet/'run-status.json',result)
        archive_packet(packet,'kv-'+name+'-memtable-capacity-v30-completed')
        if name != 'f5b':
            logical_root = next(a.split('=',1)[1] for a in plan['argv'] if a.startswith('axiom.dbpath='))
            delete_child(plan['namespace'],logical_root,packet,env)
        result['state']='PASS'
        shutil.copy2(packet/'summary.json',PRESERVE/('kv-'+name+'-memtable-capacity-v30-summary.json'))
    except BaseException as error:
        result.update(state='FAILED',error=repr(error));raise
    finally:
        if permissions_changed:
            rc = subprocess.run(['sudo','-n','chown',f'{original.st_uid}:{original.st_gid}',DEVICE]).returncode
            rc |= subprocess.run(['sudo','-n','chmod',oct(stat.S_IMODE(original.st_mode))[2:],DEVICE]).returncode
            result['permission_restore']='PASS' if rc == 0 else 'FAILED'
            if rc: result['state']='FAILED'
        result['finished_utc']=observe.utc();save(packet/'run-status.json',result)
        save(PRESERVE/('kv-'+name+'-memtable-capacity-v30-controller-final.json'),result)
        append(tracked,state='EXITED' if result['state']=='PASS' else 'FAILED',
               exit=0 if result['state']=='PASS' else 1,finished_utc=observe.utc())

if __name__ == '__main__':
    def interrupted(signum,frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM,interrupted)
    main()
