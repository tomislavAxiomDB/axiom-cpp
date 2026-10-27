"""Bind the existing synchronous transaction runner to the qualified candidate."""
from pathlib import Path
import signal, sys, types
sys.dont_write_bytecode=True
import candidate_guards as guards

def main():
    path=guards.R/'pipeline-profile-v32/followups/run_tx.py'
    assert guards.digest(path)==guards.read(guards.S/'derivation-inputs.json')['sha256'][str(path)]
    source=path.read_text()
    changes=[('from followup_guards import','from candidate_guards import',1),
        ('axiom-ycsb-eval-relational-durable-v32.service','axiom-ycsb-eval-relational-page-checksums-20261027.service',1),
        ("ROOT / 'source-v32-manifest.json'","FOLLOWUPS / 'candidate-manifest.json'",2),
        ("        before = catalog(); write_json(PACKET / 'catalog-before.json', before)",
         "        before = catalog()\n        from candidate_guards import validate_initial_catalog\n        validate_initial_catalog(before)\n        write_json(PACKET / 'catalog-before.json', before)",1),
        ("    result = {'started_utc': utc(), 'unit': UNIT, 'controller_pid': os.getpid()}",
         "    result = {'started_utc': utc(), 'unit': UNIT, 'controller_pid': os.getpid(), 'controller_start_ticks': int(pathlib.Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19])}",1)]
    for old,new,count in changes:
        assert source.count(old)==count,(path,old);source=source.replace(old,new)
    module=types.ModuleType('candidate_tx_runner');module.__file__=str(guards.S/'run_tx.py')
    exec(compile(source,module.__file__,'exec'),module.__dict__)
    module.main()

if __name__=='__main__':
    def interrupted(signum,frame): raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM,interrupted)
    main()
