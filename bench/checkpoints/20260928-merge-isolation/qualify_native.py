#!/usr/bin/env python3
"""Reuse the exact growth content/reopen and offered tests, Axiom candidate only."""
import fcntl
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import qualify as engine

sys.path.insert(0, str(engine.HERE.parent/'20260926-frontier-and-realism'))
import qualify_growth as prior_gate


def main():
    root = engine.ROOT
    assert json.loads((root/'build-result.json').read_text())['state']=='ENGINE_GATES_PASS_NATIVE_REQUIRED'
    assert engine.sources() == json.loads((root/'sources.json').read_text())
    dest = root/'native-qualification'
    dest.mkdir()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-isolated-native.', dir='/mnt/nvme1'))
    engine.save(dest/'scratch.json', dict(path=str(scratch), disposable=True))
    env = {k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and
           k not in ('MALLOC_CONF','MALLOC_ARENA_MAX','LD_PRELOAD','LD_LIBRARY_PATH')}
    env.update(TZ='UTC', LC_ALL='C')
    env.update(prior_gate.properties(prior_gate.inputs.c.PREVIOUS/'environment.txt'))
    with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX|fcntl.LOCK_NB)
        for mode in ('content','offered'):
            stage=dest/('axiom-'+mode); stage.mkdir()
            old=engine.PRIOR/'native-qualification'/('axiom-'+mode)
            props=prior_gate.properties(old/'properties.txt')
            props.update({'axiom.dbpath':str(scratch/mode),
                'phase.output':str(stage/'phases.jsonl'),
                'axiom.memory_samples_path':str(stage/'memory-samples.tsv'),
                'axiom.routing_samples_path':str(stage/'routing-samples.tsv')})
            p=stage/'properties.txt'
            p.write_text(''.join(f'{k}={v}\n' for k,v in sorted(props.items())))
            argv=([str(root/'bin/native-axiom'),'axiom',str(p)] if mode=='content' else
                  [str(root/'bin/axiom'),'-db','axiom','-P',str(p),'-load','-run'])
            engine.save(stage/'command.json',argv)
            engine.save(stage/'environment.json',{k:v for k,v in env.items() if k.startswith('AXIOM_')})
            with (stage/'run.log').open('x') as out:
                child=subprocess.Popen(argv,env=env,stdout=out,stderr=subprocess.STDOUT)
                engine.save(stage/'process.json',dict(pid=child.pid,
                    start_ticks=pathlib.Path('/proc',str(child.pid),'stat').read_text().rsplit(') ',1)[1].split()[19]))
                assert child.wait()==0, stage
            log=(stage/'run.log').read_text()
            if mode=='content':
                assert 'PASS growth native variable16..256-byte keys' in log
            else:
                summary=prior_gate.validate_offered.check_metrics(stage/'phases.jsonl',10000000,
                    prior_gate.SCHEDULE,96,prior_gate.RATES)
                assert all(p['generator_qualified'] for p in summary['phases'])
                summary['native']=prior_gate.validate_offered.native.check_native(log,'axiom',False,True,summary)
                engine.save(stage/'summary.json',summary)
        engine.save(root/'qualification-result.json',dict(state='QUALIFIED',
            gates=[str(len(engine.NAMES))+' engine gates','native ordered content, variable keys/values, scans, grow/shrink, reopen',
                   '10M load and exact offered growth accounting/generator gates'],
            offered_stream_hash=summary['complete']['offered_stream_hash'], performance_claim=False))
        prior_gate.inputs.c.base.freeze(root,'qualified-artifacts.sha256',
            sorted(p for p in root.rglob('*') if p.is_file()))
        print('PASS native growth content/reopen and offered qualification',flush=True)


if __name__=='__main__': main()
