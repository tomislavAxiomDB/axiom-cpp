#!/usr/bin/env python3
"""Reproduce September's recorded benchmark settings with the user's two retained improvements."""
import ast,datetime,hashlib,json,shlex,shutil
from pathlib import Path
R=Path(__file__).resolve().parent
S=R/'ycsb-rolling-pressure-5b'
OLD=R/'ycsb-durability-waloff-final'
assert not S.exists();S.mkdir()
def save(path,value):path.write_text(json.dumps(value,indent=2)+'\n')
def digest(path):return hashlib.sha256(Path(path).read_bytes()).hexdigest()
order=['a5b','b5b','c5b','d5b','e5b','f5b']
direction={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),
 'user_directions':['Match the September 23 benchmark settings.','NO!! scheduler-on is a concrete improvement','and 5% is fine'],
 'required':{'wal':'off','page_cache_sharing':True,'rolling_bottom':True,'target_fpr':0.05,'io_scheduler':'pressure'},
 'comparison':'September commands and environment, with pressure scheduler and 5% FPR explicitly retained. Current qualified engine binary. No optimization or rebuild.',
 'authorized_differences_from_september':{'AXIOM_IO_SCHED_MODE':['off','pressure'],'AXIOM_IO_PRESSURE_FLUSH_EXEMPT':[None,'1'],'axiom.trlmap_governor_fpr':[0.025,0.05]},
 'operational_path_changes':['current binary path','copied identical properties','new output and sample paths','isolated child namespace in the same retained raw pool'],
 'prior_run':'A at rolling-bottom OFF completed and is retained as a separate result. B at rolling-bottom OFF was stopped and archived; neither counts toward this corrected matrix.'}
save(R/'rolling-pressure-5b-direction.json',direction)
roots={l:Path('/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/runs')/l for l in 'ABCD'}
roots.update({l:Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs')/l for l in 'EF'})
audit={}
for name in order:
 letter=name[0].upper();old=roots[letter];packet=S/name;packet.mkdir()
 baseline=shlex.split((old/'command.txt').read_text())
 props=Path(baseline[baseline.index('-P')+1]);shutil.copy2(props,packet/'workload.properties')
 assert digest(props)=='ba19cb9c4636e8c0101e8156825c686231106ea0c93e18362b56dca1b41da268'
 args=list(baseline);args[0]='/mnt/ebs-archive/axiom-durability-ycsb-final/ycsb';args[args.index('-P')+1]=str(packet/'workload.properties')
 replacements={'axiom.dbpath':str(packet/'logical-db'),'axiom.routing_samples_path':str(packet/'routing-samples.tsv'),
               'axiom.memory_samples_path':str(packet/'memory-samples.tsv'),'axiom.trlmap_governor_fpr':'0.05'}
 args=[a.split('=',1)[0]+'='+replacements[a.split('=',1)[0]] if '=' in a and a.split('=',1)[0] in replacements else a for a in args]
 namespace='axiom-ycsb-'+name+'-rolling.20261022';args+=['-p','axiom.storage_namespace='+namespace]
 baseline_env=dict(l.split('=',1) for l in (old/'environment.txt').read_text().splitlines() if '=' in l)
 env=dict(baseline_env);env['AXIOM_IO_SCHED_MODE']='pressure';env['AXIOM_IO_PRESSURE_FLUSH_EXEMPT']='1'
 expected=next(l.strip() for l in (old/'run.log').open() if l.startswith('AXIOM_CONFIG '))
 assert 'rolling_bottom=1 ' in expected and 'trl_governor_fpr=0.025 ' in expected and 'memory_sample_ms=250 ' in expected
 expected=expected.replace('trl_governor_fpr=0.025 ','trl_governor_fpr=0.05 ',1)
 previous=json.loads((OLD/name/'plan.json').read_text())
 plan={'name':name,'workload':letter,'records':5000000000,'operations':previous['operations'],'namespace':namespace,'packet':str(packet),
       'argv':args,'environment':env,'properties_sha256':digest(props),'control_packet':str(old),'expected_configuration':expected,
       'wal':'off','acknowledgement':'WAL disabled during load and workload.','state':'PREPARED_NOT_LAUNCHED',
       'headroom':previous['headroom'],'authorization':str(R/'rolling-pressure-5b-direction.json'),
       'september_command_sha256':digest(old/'command.txt'),'september_environment_sha256':digest(old/'environment.txt')}
 save(packet/'plan.json',plan)
 audit[name]={'september':str(old),'expected_configuration':expected,'properties_sha256':digest(props),
              'environment_differences':{k:[baseline_env.get(k),env.get(k)] for k in set(baseline_env)|set(env) if baseline_env.get(k)!=env.get(k)},
              'routing_and_memory_sampling_ms':250,'rolling_bottom':True,'scheduler':'pressure','fpr':0.05}
save(S/'plan.json',{'order':order,'records':5000000000,'wal':'off','authorization':str(R/'rolling-pressure-5b-direction.json'),
                  'prerequisite':'Stopped rolling-off B archived and its exact child retired; permissions restored. Completed rolling-off A remains separately labeled.'})
save(S/'configuration-audit.json',audit)
shutil.copy2(OLD/'tx-review.json',S/'tx-review.json')
shutil.copy2(roots['A']/'verify_full_cache.py',R/'verify_rolling_pressure_cache.py')

# Preserve all existing correctness and accounting checks. Their configuration
# comparison now uses the independently validated September-derived plan.
old_checks=(R/'waloff_v16_common.py').read_text();node=next(n for n in ast.parse(old_checks).body if isinstance(n,ast.FunctionDef) and n.name=='validate_runtime')
checks=ast.get_source_segment(old_checks,node)
checks=checks.replace("assert metrics['effective_configuration'] == waloff_config(read(f'kv-sharing-{letter}-v16-summary.json')['effective_configuration'])", "assert metrics['effective_configuration'] == json.loads((packet/'plan.json').read_text())['expected_configuration']")
checks=checks.replace("return dict(state='PASS', wal_disabled=True", "sampled = verify_rolling_pressure_cache.verify(packet)\n    return dict(state='PASS', sampled_memory=sampled, wal_disabled=True")
checks=checks.replace('Constructor configuration, foreground charged-cache counters, terminal budget counters; unchanged memory_sample_ms=0 supplies no continuous joint-budget samples.', 'Constructor configuration, foreground counters, terminal budget counters and the unchanged September validator over 250 ms memory samples.')
checks='import json,re\nimport verify_rolling_pressure_cache\n\n'+checks+'\n'
ast.parse(checks);(R/'rolling_pressure_ycsb_checks.py').write_text(checks)

source=(R/'run_ycsb_durability_waloff_final.py').read_text()
source=source.replace("SERIES = R / 'ycsb-durability-waloff-final'", "SERIES = R / 'ycsb-rolling-pressure-5b'")
source=source.replace('import waloff_v16_common as sharing_v16_common','import rolling_pressure_ycsb_checks as sharing_v16_common\nfrom validate_rolling_pressure_5b_plan import validate_plan, validate_predecessor')
begin=source.index('def validate_stopped_wal_on_load(');end=source.index('def append(',begin);source=source[:begin]+source[end:]
begin=source.index("    if summary['state'] != 'PASS'");end=source.index('    # Completed/stopped identities',begin)
source=source[:begin]+"    assert summary['state'] == 'PASS'\n"+source[end:]
begin=source.index('def finish_prior_tx(');end=source.index('def main():',begin);source=source[:begin]+source[end:]
source=source.replace("plan = json.loads((packet/'plan.json').read_text())", "plan = validate_plan(name)")
source=source.replace('validate_stopped_wal_on_load()', 'validate_predecessor()')
source=source.replace("f'axiom-ycsb-eval-static-{name}-durability-waloff-final.service'", "f'axiom-ycsb-eval-static-{name}-rolling-pressure-5b.service'")
source=source.replace("'kv-'+name+'-durability-waloff-final", "'kv-'+name+'-rolling-pressure-5b")
source=source.replace("    reopened = [a.partition('=')[0]", "    changes.update({'axiom.routing_samples_path':str(packet/'reopen-routing-samples.tsv'), 'axiom.memory_samples_path':str(packet/'reopen-memory-samples.tsv')})\n    reopened = [a.partition('=')[0]")
ast.parse(source);(R/'run_ycsb_rolling_pressure_5b.py').write_text(source)

sequence=(R/'run_ordered_ycsb_durability_waloff_final.py').read_text()
sequence=sequence.replace('from run_ycsb_durability_waloff_final import validate_stopped_wal_on_load','from validate_rolling_pressure_5b_plan import validate_predecessor, validate_plan')
sequence=sequence.replace("S=R/'ycsb-durability-waloff-final';OLD=R/'ycsb-durability-final'", "S=R/'ycsb-rolling-pressure-5b';OLD=R/'ycsb-durability-waloff-final'")
sequence=sequence.replace("'predecessor':str(OLD/'a5b')", "'predecessor':str(OLD/'b5b')")
sequence=sequence.replace('validate_stopped_wal_on_load()', 'validate_predecessor()\n for name in order:validate_plan(name)')
sequence=sequence.replace("status['wal_on_predecessor']='STOPPED_AFTER_COMPLETED_LOAD_ARCHIVED_AND_RETIRED'", "status['predecessor_state']='ROLLING_OFF_B_STOPPED_ARCHIVED_AND_RETIRED'")
sequence=sequence.replace("'-durability-waloff-final.service'", "'-rolling-pressure-5b.service'")
sequence=sequence.replace("R/'run_ycsb_durability_waloff_final.py'", "R/'run_ycsb_rolling_pressure_5b.py'")
sequence=sequence.replace('Run WAL-off 5B A-F after the user-stopped WAL-on load is archived and retired.','Run 5B A-F with rolling bottom, pressure scheduling and 5% FPR after exact configuration validation.')
ast.parse(sequence);(R/'run_ordered_ycsb_rolling_pressure_5b.py').write_text(sequence)
monitor=(R/'status_ycsb_durability_waloff_final.py').read_text().replace("S=R/'ycsb-durability-waloff-final'", "S=R/'ycsb-rolling-pressure-5b'")
(R/'status_ycsb_rolling_pressure_5b.py').write_text(monitor)
print('Prepared A-F directly from September commands: rolling ON, pressure scheduler ON, FPR 5%, WAL OFF, sharing ON. No launch yet.')
