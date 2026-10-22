#!/usr/bin/env python3
"""Small file-pool lifecycle checks, separate from representative resources."""
import fcntl
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import subprocess

R = pathlib.Path(__file__).resolve().parent
OUT = R / 'ycsb-namespace-checks-final'
BIN = pathlib.Path('/mnt/ebs-archive/axiom-durability-ycsb-final')
CAPACITY = 256 << 20

def catalog():
    source = '/mnt/nvme1/axiom-scan-empty-owner-release.20261011.233500/postrun/inspect_storage_pool.py'
    spec = importlib.util.spec_from_file_location('read_pool', source)
    mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
    fd = os.open(OUT / 'pool', os.O_RDONLY)
    try:
        info, nodes, _ = mod.load_catalog(lambda at, n: os.pread(fd, n, at), CAPACITY, CAPACITY)
        result = {}
        for n in nodes:
            h = hashlib.sha256()
            for unit, valid in n['allocations']:
                # Include allocated payload bytes, including unused pages, so
                # an accidental overwrite of any retained extent is detected.
                h.update(os.pread(fd, 1 << 20, info['data_start_bytes'] + unit * (1 << 20)))
            result[n['name'].decode()] = {'directory': n['directory'], 'bytes': n['size'],
                'allocations': n['allocations'], 'payload_sha256': h.hexdigest()}
        return result
    finally:
        os.close(fd)

def run(name, argv, expected=0):
    with (OUT / (name + '.log')).open('w') as out:
        p = subprocess.run(list(map(str, argv)), env=ENV, stdout=out, stderr=subprocess.STDOUT, timeout=180)
    assert (p.returncode == 0) == (expected == 0), (name, p.returncode)
    return (OUT / (name + '.log')).read_text()

def check_log(text):
    assert 'Run operations(ops): 10000' in text
    errors = re.findall(r'\[axiom-ycsb-read-failures\] not_found=(\d+) get_error=(\d+) decode_error=(\d+)', text)
    assert errors and all(x == ('0','0','0') for x in errors), errors
    assert not re.search(r'FATAL:|terminate called|Assertion .*failed|Segmentation fault', text)
    scans = [dict(re.findall(r'(\w+)=([^ ]+)', line)) for line in text.splitlines() if line.startswith('[axiom-scan] ')]
    for row in scans:
        for key in ('errors', 'decode_errors'):
            if key in row: assert int(row[key]) == 0, row

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    assert json.loads((R / 'benchmark-build-durability-final.json').read_text())['state'] == 'PASS'
    OUT.mkdir(exist_ok=False)
    ENV = {k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
    ENV.update(json.loads((R / 'ycsb-durability-final/a1b/plan.json').read_text())['environment'])
    root = str(OUT / 'logical-root')
    run('create', [R / 'ycsb-v17/axiom-build/axiom-storage', 'create-file', OUT / 'pool', CAPACITY])
    base = [str(BIN / 'ycsb'), '-db', 'axiom', '-threads', '4', '-P', str(R / 'kv/storage_pool_ycsb.properties')]
    settings = {'recordcount':20000, 'operationcount':10000, 'loadthreadcount':2, 'runthreadcount':4,
                'readproportion':1, 'updateproportion':0, 'insertproportion':0, 'scanproportion':0,
                'readmodifywriteproportion':0, 'requestdistribution':'uniform',
                'axiom.storage_backend':'file', 'axiom.storage_path':str(OUT / 'pool'), 'axiom.dbpath':root,
                'axiom.memtable_shards':2, 'axiom.adaptive_memtable_shards':'false',
                'axiom.memtable_bytes':262144,
                'axiom.memtable_pipeline_budget_bytes':8388608, 'axiom.flush_threads':2,
                'axiom.compaction_threads':2, 'axiom.k_l0':2, 'axiom.k_general':2,
                'axiom.trlmap_bsp':12, 'axiom.page_cache_bytes':65536, 'axiom.page_cache_share_pipeline':'true'}
    for k,v in settings.items(): base += ['-p', f'{k}={v}']
    check_log(run('root-load', base + ['-s','-load','-run']))
    retained = catalog()
    child = 'child-check-final'
    namespaced = base + ['-p','axiom.storage_namespace=' + child]
    check_log(run('child-load', namespaced + ['-s','-load','-run']))
    after = catalog()
    assert all(after.get(k) == v for k,v in retained.items()), 'retained root changed'
    check_log(run('root-reopen', base + ['-s','-run']))
    check_log(run('child-reopen', namespaced + ['-s','-run']))
    before_delete = catalog()
    manifest = {'confirm_namespace':child, 'backing':str(OUT/'pool'), 'logical_root':root,
                'capacity_bytes':CAPACITY, 'entries':[{'name':k,'directory':v['directory'],'bytes':v['bytes']}
                for k,v in before_delete.items() if k == child or k.startswith(child + '/')]}
    expected = OUT / 'delete.json'; expected.write_text(json.dumps(manifest))
    delete = [BIN/'namespace-delete','file',OUT/'pool',root,child,expected]
    invalid = dict(manifest, confirm_namespace='wrong-child'); expected.write_text(json.dumps(invalid))
    run('refuse-wrong-child', delete, expected=1)
    assert catalog() == before_delete, 'failed guard changed storage'
    expected.write_text(json.dumps(manifest))
    run('delete-child', delete)
    after_delete = catalog()
    assert all(after_delete.get(k) == v for k,v in before_delete.items() if k != child and not k.startswith(child+'/'))
    assert not any(k == child or k.startswith(child + '/') for k in after_delete)
    check_log(run('root-after-delete', base + ['-s','-run']))
    result = {'state':'PASS', 'scope':'Small file-pool namespace/reopen/deletion checks; no representative performance claim',
              'retained_payload_unchanged':True,'wrong_namespace_refused':True,'root_reopened_after_child_deletion':True}
    (OUT/'result.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result))
