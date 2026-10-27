"""Remove only verified, unopened Turtle mappings after its completed run."""
from pathlib import Path
import datetime, fcntl, importlib.util, json, os, shutil, stat, subprocess
P=Path(__file__).resolve().parent
T=Path('/mnt/ebs-archive/axiom-turtle-integration-20261024/threadsweep-20261027')
D=T.parent/'raw-device-20261026';DEV='/dev/nvme2n1'
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    assert json.loads((P/'benchmark-build.json').read_text())['state']=='PASS'
    assert json.loads((T/'status.json').read_text())['state']=='PASS'
    unit='axiom-ycsb-native-calibration-turtle-5b-threadsweep-20261027.service'
    args=['systemctl','--user','show',unit]
    for key in ('MainPID','ActiveState','SubState','Result','ExecMainStatus','RemainAfterExit'):args+=['-p',key]
    props=dict(line.split('=',1) for line in subprocess.check_output(args,text=True).splitlines())
    assert props['MainPID']=='0' and props['Result']=='success' and props['ExecMainStatus']=='0'
    assert props['ActiveState']=='inactive' or (props['SubState']=='exited' and props['RemainAfterExit']=='yes')
    identities=[];pending={}
    for line in (T/'tracked-service.status').read_text().splitlines():
        key,_,value=line.partition('=')
        if key in ('service_pid','ycsb_pid'):pending[key]=int(value)
        if key in ('service_start_ticks','ycsb_start_ticks'):
            pid=pending[key.replace('_start_ticks','_pid')];ticks=int(value);path=Path('/proc')/str(pid)/'stat'
            assert not path.exists() or int(path.read_text().rsplit(')',1)[1].split()[19])!=ticks
            identities.append({'pid':pid,'start_ticks':ticks,'gone':True})
    assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()=='AWS648C7147E0B6DA632'
    assert subprocess.run(['findmnt','-rn','-S',DEV],stdout=subprocess.DEVNULL).returncode==1
    assert subprocess.run(['sudo','-n','fuser',DEV],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
    current=os.stat(DEV);assert (current.st_uid,current.st_gid,stat.S_IMODE(current.st_mode))==(0,6,0o660)
    spec=importlib.util.spec_from_file_location('tail_mapping',D/'nvme2_tail.py');module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
    tables={}
    for row in module.layout():
        table=subprocess.check_output(['sudo','-n','dmsetup','table',row['dm']],text=True).strip()
        assert table==f"0 {row['bytes']//512} linear {os.major(current.st_rdev)}:{os.minor(current.st_rdev)} {row['start_byte']//512}",table
        assert subprocess.check_output(['sudo','-n','dmsetup','info','-c','--noheadings','-o','open',row['dm']],text=True).strip()=='0'
        tables[row['dm']]=table
    old=D/'nvme2-tail-teardown.json'
    if old.exists():shutil.copy2(old,P/'prior-tail-teardown.json')
    with (P/'tail-teardown.log').open('w') as out:subprocess.run(['python3',str(D/'nvme2_tail.py'),'teardown'],check=True,stdout=out,stderr=subprocess.STDOUT)
    result={'state':'PASS','utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'completed_turtle_unit':unit,'unit_state':props,'identities':identities,'verified_tables':tables,'teardown':json.loads((D/'nvme2-tail-teardown.json').read_text()),'data_preservation':'Only mappings removed; Turtle tail data untouched outside the Axiom pool.'}
    (P/'tail-teardown.json').write_text(json.dumps(result,indent=2)+'\n')
    print('PASS verified five unopened Turtle mappings removed; data preserved')
