#!/usr/bin/env python3
"""Prepare the already requested sequence; never build, run, or choose an engine."""
from pathlib import Path
import ast, datetime, hashlib, json, shutil
r=Path(__file__).resolve().parent
old=r/'ycsb-durability-v21'; new=r/'ycsb-durability-final'
assert not new.exists()
new.mkdir()
order=['e1b','a1b','a5b','b5b','c5b','d5b','e5b','f5b']
def rename(text):
 return text.replace('durability-v21','durability-final').replace('durability_v21','durability_final').replace('ycsb-namespace-checks-v21','ycsb-namespace-checks-final').replace('qualify_ycsb_namespace_v21','qualify_ycsb_namespace_final').replace('/axiom-durability-ycsb','/axiom-durability-ycsb-final')
for name in order:
 src=old/name;dst=new/name;dst.mkdir()
 original=json.loads((src/'plan.json').read_text())
 plan=json.loads(rename(json.dumps(original)))
 plan['namespace']='axiom-ycsb-'+name+'-durable.20261022'
 plan['argv']=[('axiom.storage_namespace='+plan['namespace']) if a.startswith('axiom.storage_namespace=') else a for a in plan['argv']]
 for key in ['records','operations','environment','expected_configuration','properties_sha256','wal','acknowledgement']:
  assert plan[key]==original[key],key
 shutil.copy2(src/'workload.properties',dst/'workload.properties')
 assert hashlib.sha256((dst/'workload.properties').read_bytes()).hexdigest()==original['properties_sha256']
 (dst/'plan.json').write_text(json.dumps(plan,indent=2)+'\n')
shutil.copy2(old/'headroom-evidence.json',new/'headroom-evidence.json')
series=json.loads(rename((old/'plan.json').read_text()))
series.update(order=order, created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
 prerequisite='Finish v22; choose the best completed synchronous TX result per explicit user direction; qualify namespace adapter; commit selected implementation; then execute this order.',
 selection='Not selected yet; tx-review.json must record the actual completed result and commit.')
(new/'plan.json').write_text(json.dumps(series,indent=2)+'\n')
for filename in ['build_ycsb_durability_v21.py','qualify_ycsb_namespace_v21.py','run_ycsb_durability_v21.py','run_ordered_ycsb_durability_v21.py']:
 source=rename((r/filename).read_text())
 # Resource observer is v22's corrected read-only sampler, regardless of which
 # completed engine is selected. It is not a source-version selection.
 source=source.replace('import run_relational_durable_v21 as observe','import run_relational_durable_v22 as observe')
 if filename.startswith('build_'):
  source=source.replace("assert json.loads((R / 'relational-durable-v21/run-status.json').read_text())['state'] == 'PASS'", "assert json.loads((R / 'relational-durable-v22/run-status.json').read_text())['state'] == 'PASS'\n    review = json.loads((R / 'ycsb-durability-final/tx-review.json').read_text())\n    assert json.loads(Path(review['selected_run']) / 'run-status.json').get('state') == 'PASS'".replace("json.loads(Path(review['selected_run']) / 'run-status.json')", "json.loads((pathlib.Path(review['selected_run']) / 'run-status.json').read_text())"))
  source=source.replace("(R / 'validation-durability-final.json')", "pathlib.Path(review['qualification'])")
  source=source.replace("(R / 'source-v21-manifest.json')", "pathlib.Path(review['source_manifest'])")
 if filename.startswith('run_ycsb_'):
  source=source.replace("for version in ('v18','v19','v20','v21'):", "for version in ('v18','v19','v20','v21','v22'):")
  source=source.replace("if version == 'v21' else", "if version in ('v21','v22') else")
  needle="    before = observe.catalog()\n    nodes = before['nodes']"
  replacement="""    # Completed/stopped identities must be gone before deleting an archived child.
    completed = json.loads((packet/'run-status.json').read_text())
    unit = completed['unit']
    assert subprocess.check_output(['systemctl','--user','show',unit,'--property=MainPID','--value'],text=True).strip() == '0'
    native = completed.get('native_pid')
    if native:
        identity = Path('/proc')/str(native)/'stat'
        assert not identity.exists() or int(identity.read_text().rsplit(')',1)[1].split()[19]) != completed['native_start_ticks']
    before = observe.catalog()
    nodes = before['nodes']"""
  # A YCSB child is retired by its own live controller after native/reopen exit;
  # only predecessor TX controllers must be absent at this point.
  replacement=replacement.replace("    completed = json.loads", "    completed = json.loads").replace("    assert subprocess.check_output", "    if packet.parent == R:\n        assert subprocess.check_output")
  assert needle in source
  source=source.replace(needle,replacement)
 if filename.startswith('run_ordered_'):
  source=source.replace("assert json.loads((R / 'relational-durable-v21/run-status.json').read_text())['state'] == 'PASS'", "assert json.loads((R / 'relational-durable-v22/run-status.json').read_text())['state'] == 'PASS'\n    assert subprocess.check_output(['git','rev-parse','HEAD'],cwd='/home/ubuntu/axiom-pressure-service',text=True).strip() == review['commit_sha']")
  source=source.replace("    run_step('build', 'build_ycsb_durability_final.py')\n    run_step('namespace-checks', 'qualify_ycsb_namespace_final.py')", "    assert json.loads((R/'benchmark-build-durability-final.json').read_text())['state'] == 'PASS'\n    assert json.loads((R/'ycsb-namespace-checks-final/result.json').read_text())['state'] == 'PASS'")
 target=r/rename(filename)
 ast.parse(source,filename=str(target));target.write_text(source)
(new/'preparation.json').write_text(json.dumps({'state':'PREPARED_NOT_LAUNCHED','order':order,'configuration_identical_to_prepared_v21':True,'engine_selection':'pending completed v22','no_build_or_benchmark_started':True},indent=2)+'\n')
print(new)
