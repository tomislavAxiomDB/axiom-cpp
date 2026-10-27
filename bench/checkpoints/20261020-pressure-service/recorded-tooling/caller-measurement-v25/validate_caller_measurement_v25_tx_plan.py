import hashlib,json
from pathlib import Path
R=Path(__file__).resolve().parent
S=R/'relational-durable-v25';OLD=R/'relational-durable-v23'
def validate_tx_plan():
 plan=json.loads((S/'plan.json').read_text());old=json.loads((OLD/'plan.json').read_text())
 argv=[a.replace(str(OLD),str(S)) for a in old['argv']]
 argv[0]='/mnt/ebs-archive/axiom-caller-measurement-v25-bin/axiom-relational-mixed'
 argv[argv.index('--db')+1]=argv[argv.index('--db')+1].replace('axiom-durable-tx-v23.20261022','axiom-durable-tx-v25.20261022')
 assert plan['argv']==argv,'TX command drift'
 assert plan['environment']==old['environment'],'TX environment drift'
 for name in ('snapshot_production_profile.json','relational_mixed_profile.json'):
  assert (S/name).read_bytes()==(OLD/name).read_bytes(),'TX profile drift: '+name
 return plan
