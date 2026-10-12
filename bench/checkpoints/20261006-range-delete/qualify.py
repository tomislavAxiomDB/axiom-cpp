#!/usr/bin/env python3
"""Qualify M3 point/range deletes, atomic batches and write admission.

Run engine gates and the unchanged frozen adapter's existing functional gates.
This is correctness/compatibility qualification, not a new performance control.
Range coverage, whole-run reclamation and recovery bindings are included.
Snapshots and WAL replay remain outside this candidate.
"""
import fcntl
import importlib.util
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import datetime

HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('isolated_engine', HERE.parent/'20260928-merge-isolation/qualify.py')
engine = importlib.util.module_from_spec(spec)
spec.loader.exec_module(engine)
ROOT = pathlib.Path(os.environ['SEMANTICS_QUAL_ROOT'])
BUILD = pathlib.Path(os.environ['SEMANTICS_BUILD'])
REPO = pathlib.Path('/home/ubuntu/axiom-semantics-first')
engine.ROOT, engine.REPO = ROOT, REPO
NAMES = [*engine.NAMES, 'optional_compaction_modes', 'trl_empty_level_birth', 'trl_fresh_incoming',
         'trl_lazy_widen', 'trl_governor_freeze', 'trl_flush_lazy_batch', 'trl_staging_independence',
         'caller_slack', 'geometric_deepening', 'exact_carry_lookahead',
         'bottom_epoch_crash_recovery', 'preterminal_fold', 'upper_cohort_fusion',
         'trl_memory_geometry', 'trl_memory_accounting', 'trl_min_known_bits',
         'database_get_boundary', 'database_get_continuation']
NAMES += ['database_delete', 'write_batch', 'write_sequence_domain', 'pending_compaction_recency',
          'flush_metadata_commit', 'parallel_flush_metadata_commit',
          'typed_flush_metadata_commit', 'typed_parallel_flush_metadata_commit']
NAMES = sorted(set(NAMES + [
    'database_batch', 'database_batch_coalesced', 'database_batch_fused',
    'batch_flush', 'database_get_probe', 'database_write_stalls',
    'database_write_stalls_coalesced', 'database_write_stalls_fused',
    'memtable_budget', 'memtable_slot_storage', 'memtable_shard_leases',
    'hazard_slot_domain', 'fence_restart', 'wal_write_pipeline', 'wal_async_sync',
    'wal_pipeline_handoff']))
NAMES = sorted(set(NAMES + ['range_tombstone_index', 'range_tombstone_codec',
    'range_tombstone_metadata', 'database_range_delete', 'database_range_delete_coalesced',
    'database_range_delete_fused', 'database_range_reclamation',
    'database_range_empty_cohorts', 'run_generation']))
assert not set(NAMES) & {'database_nowal_rotation', 'fuzzer', 'zstreamtest'}
PRIOR = engine.PRIOR
run, save, digest = engine.run, engine.save, engine.digest
GATE_MODES = ('legacy', 'paced')
MODES = ('paced',)


def environment():
    return {k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and
            k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}


def build():
    (ROOT/'bin').mkdir()
    original = engine.sources()
    save(ROOT/'sources.json', original)
    save(ROOT/'provenance.json', dict(base_commit=subprocess.check_output(
        ['git','rev-parse','HEAD'],cwd=REPO,text=True).strip(), build=str(BUILD),
        baseline=str(PRIOR), modes=MODES, scope='M3 point/range deletion, whole-run reclamation, atomic batches and no_slowdown; snapshots and WAL recovery remain open'))
    with (ROOT/'candidate.patch').open('x') as out:
        subprocess.run(['git','diff','--','include','src','tests','CMakeLists.txt'],
                       cwd=REPO,stdout=out,check=True)
    untracked = subprocess.check_output(['git','ls-files','--others','--exclude-standard',
        'include','src','tests','CMakeLists.txt'], cwd=REPO, text=True).split()
    for rel in untracked:
        target = ROOT/'untracked'/rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(REPO/rel, target)
    for path in ():
        shutil.copyfile(REPO/path, ROOT/pathlib.Path(path).name)
    run('configure', cwd=REPO, argv=['cmake','-S',REPO,'-B',BUILD,'-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON','-DBUILD_TESTING=ON',
        *[f'-DFETCHCONTENT_SOURCE_DIR_{name.upper()}=/home/ubuntu/axiom-cpp/build/_deps/{name}-src'
          for name in ('xxhash','abseil','zstd','nlohmann_json')]])
    regex = '^(' + '|'.join(NAMES) + ')$'
    tests = json.loads(subprocess.check_output(['ctest','--show-only=json-v1','-R',regex],cwd=BUILD))['tests']
    assert {t['name'] for t in tests} == set(NAMES)
    declared = dict(re.findall(r'^add_test\((\w+) "([^"]+)"',
                              (BUILD/'CTestTestfile.cmake').read_text(), re.M))
    targets = sorted({pathlib.Path(declared[name]).name for name in NAMES})
    run('build', cwd=REPO, argv=['cmake','--build',BUILD,'--target','axiom_core',*targets,'--parallel','24'])
    for mode in GATE_MODES:
        env = {**environment(), 'TMPDIR':'/mnt/nvme1', 'AXIOM_PRETERMINAL_FOLD':'1',
               'AXIOM_OPTIONAL_COMPACTION_MODE':mode}
        run('gates-'+mode, ['ctest','--output-on-failure','-j','1','-R',regex],cwd=BUILD,env=env)
    old = json.loads((PRIOR/'build-result.json').read_text())
    for path, expected in old['common_objects'].items():
        assert digest(path) == expected, path
    recipes = json.loads(pathlib.Path('/home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/build/commands.json').read_text())
    replacements, adapters = {}, {}
    for command in recipes:
        if command['label'] not in ('compile-axiom-axiom_db','compile-axiom-memory_ledger'):
            continue
        # The frozen recipe names the tree it was first built from. Compile
        # the adapters against THIS engine's headers, or Database layout
        # differs between adapter and libaxiom_core (a67f1f77 segfault).
        args = [a.replace('/home/ubuntu/axiom-rolling-oversized/', str(REPO)+'/')
                for a in command['argv']]
        assert not any('axiom-rolling-oversized' in a for a in args), args
        assert '-I'+str(REPO/'include') in args, 'adapter not compiled against candidate headers'
        source = args[args.index('-c')+1]
        before = digest(source)
        old_object = args[args.index('-o')+1]
        output = str(BUILD/pathlib.Path(old_object).name)
        args[args.index('-o')+1] = output
        run(command['label'], args, cwd=REPO)
        assert digest(source) == before
        replacements[old_object] = output
        adapters[source] = dict(source_sha256=before, object=output, object_sha256=digest(output))
    assert len(replacements) == 2
    frozen_inputs = {}
    for command in json.loads((PRIOR/'commands.json').read_text()):
        if command['label'] not in ('link-axiom','link-native-axiom'): continue
        args = []
        for arg in command['argv']:
            if arg.endswith('/libaxiom_core.a'):
                args.append(str(BUILD/'libaxiom_core.a'))
            elif arg in replacements:
                args.append(replacements[arg])
            else:
                args.append(arg)
                if arg.endswith(('.o','.a')) and pathlib.Path(arg).is_file():
                    frozen_inputs[arg] = digest(arg)
        output = 'native-axiom' if command['label']=='link-native-axiom' else 'axiom'
        args[args.index('-o')+1] = str(ROOT/'bin'/output)
        run(command['label'],args,cwd=REPO)
    assert original == engine.sources(), 'engine source changed during qualification'
    save(ROOT/'build-result.json',dict(state='ENGINE_GATES_PASS_NATIVE_REQUIRED',
        binaries={p.name:digest(p) for p in (ROOT/'bin').iterdir()}, tests=NAMES, modes=GATE_MODES,
        frozen_inputs=frozen_inputs, adapters=adapters,
        common_driver='unchanged qualified extended-growth objects',
        native_library_sha256=digest(BUILD/'libaxiom_core.a')))


def native():
    sys.path.insert(0,str(HERE.parent/'20260926-frontier-and-realism'))
    import qualify_growth as prior_gate
    dest = ROOT/'native-qualification'; dest.mkdir()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-semantics-point-native.',dir='/mnt/nvme1'))
    save(dest/'scratch.json',dict(path=str(scratch),disposable=True))
    env = {**environment(), 'TZ':'UTC','LC_ALL':'C'}
    env.update(prior_gate.properties(prior_gate.inputs.c.PREVIOUS/'environment.txt'))
    hashes = []
    for policy in MODES:
        arm_env = {**env, 'AXIOM_OPTIONAL_COMPACTION_MODE':policy}
        for kind in ('content','offered'):
            label = policy+'-'+kind
            print('native-'+label,flush=True)
            stage=dest/label; stage.mkdir()
            props=prior_gate.properties(PRIOR/'native-qualification'/('axiom-'+kind)/'properties.txt')
            props.update({'axiom.dbpath':str(scratch/label),
                'phase.output':str(stage/'phases.jsonl'),
                'axiom.memory_samples_path':str(stage/'memory-samples.tsv'),
                'axiom.routing_samples_path':str(stage/'routing-samples.tsv')})
            path=stage/'properties.txt'
            path.write_text(''.join(f'{k}={v}\n' for k,v in sorted(props.items())))
            argv=([str(ROOT/'bin/native-axiom'),'axiom',str(path)] if kind=='content' else
                  [str(ROOT/'bin/axiom'),'-db','axiom','-P',str(path),'-load','-run'])
            save(stage/'command.json',argv)
            save(stage/'environment.json',{k:v for k,v in arm_env.items() if k.startswith('AXIOM_')})
            with (stage/'run.log').open('x') as out:
                child=subprocess.Popen(argv,env=arm_env,stdout=out,stderr=subprocess.STDOUT)
                save(stage/'process.json',dict(pid=child.pid,
                    start_ticks=pathlib.Path('/proc',str(child.pid),'stat').read_text().rsplit(') ',1)[1].split()[19]))
                assert child.wait()==0,stage
            log=(stage/'run.log').read_text()
            assert f'optional_compaction_mode={policy}' in log, 'wrong policy selected'
            if kind=='content':
                assert 'PASS growth native variable16..256-byte keys' in log
            else:
                summary=prior_gate.validate_offered.check_metrics(stage/'phases.jsonl',10000000,
                    prior_gate.SCHEDULE,96,prior_gate.RATES)
                assert all(p['generator_qualified'] for p in summary['phases'])
                summary['native']=prior_gate.validate_offered.native.check_native(log,'axiom',False,True,summary)
                save(stage/'summary.json',summary)
                hashes.append(summary['complete']['offered_stream_hash'])
    assert len(set(hashes))==1,'mode qualification generator streams differ'
    assert engine.sources()==json.loads((ROOT/'sources.json').read_text())
    save(ROOT/'qualification-result.json',dict(state='QUALIFIED',modes=MODES,
        gate_modes=GATE_MODES,
        gates=[f'{len(NAMES)} engine gates per mode (legacy, paced)',
               'native variable content, grow/shrink, scans and six reopen epochs per mode',
               '10M load and exact offered accounting/generator gates per mode'],
        offered_stream_hash=hashes[0],performance_claim=False))
    prior_gate.inputs.c.base.freeze(ROOT,'qualified-artifacts.sha256',
        sorted(p for p in ROOT.rglob('*') if p.is_file() and p.name not in ('status.json', 'driver.log')))
    print('PASS M3 range-delete candidate functionality and adapter compatibility qualified',flush=True)


def main():
    assert not sys.argv[1:]
    state = dict(state='RUNNING', started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                 pid=os.getpid(), start_ticks=pathlib.Path('/proc/self/stat').read_text().rsplit(') ',1)[1].split()[19],
                 tests_per_mode=len(NAMES), performance_claim=False)
    def status():
        (ROOT/'status.json').write_text(json.dumps(state, indent=2) + '\n')
    status()
    try:
        with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
            fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
            build()
            native()
        state['state'] = 'PASS'
    except BaseException as error:
        state.update(state='FAILED', failure=repr(error))
        raise
    finally:
        state['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        status()


if __name__=='__main__': main()
