"""Use the existing v37 A/E lifecycle and effective-profile checks unchanged."""
from pathlib import Path
import importlib.util, signal, sys, types
sys.dont_write_bytecode=True
import candidate_guards as guards

def main():
    name=sys.argv[1]
    assert name in ('a5b','e5b')
    prior=guards.R/('pipeline-4x-rssmatch-a-v37' if name=='a5b' else 'pipeline-4x-rssmatch-e-v37')
    sys.path.insert(0,str(prior))
    spec=importlib.util.spec_from_file_location('inherited_v37',prior/'run_arm.py')
    inherited=importlib.util.module_from_spec(spec);spec.loader.exec_module(inherited)
    lifecycle=inherited.prepared_runner().lifecycle
    lifecycle.validate_initial_catalog=guards.validate_initial_catalog
    lifecycle.PRESERVE=guards.S/'archives'
    path=guards.R/'pipeline-profile-v32/full5b/run_arm.py'
    assert guards.digest(path)==guards.read(guards.S/'derivation-inputs.json')['sha256'][str(path)]
    source=path.read_text()
    old='from validate_plan import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references'
    assert source.count(old)==1; source=source.replace(old,old.replace('validate_plan import','candidate_guards import'))
    assert source.count('pipeline-profile-v32-full5b')==4
    source=source.replace('pipeline-profile-v32-full5b','page-checksums-20261027')
    runner=types.ModuleType('candidate_kv_runner');runner.__file__=str(guards.S/'run_arm.py')
    exec(compile(source,runner.__file__,'exec'),runner.__dict__)
    runner.lifecycle=lifecycle
    runner.main()

if __name__=='__main__':
    def interrupted(signum,frame): raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM,interrupted)
    main()
