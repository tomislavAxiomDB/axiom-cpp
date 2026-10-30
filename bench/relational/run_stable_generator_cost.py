#!/usr/bin/env python3
"""Run paired standalone O_DIRECT stable-generator cost fixtures under flock.

No native Axiom engine is launched or configured. The caller supplies a qualified
binary/build manifest and a new scratch directory directly below /mnt/nvme1.
"""
from __future__ import annotations

import argparse
from collections import defaultdict
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

import run_learned_disk_simulation as base

SEEDS = (42001, 42002, 42003)
DATASETS = ('nonlinear_bytes', 'psl', 'random_bytes')
PROFILES = ('uniform_live', 'recent_hot')
BUDGET_ROOT = Path('/mnt/ebs-archive/axiom-relational-constraints.20261028/research/learned-function-membership-bench/full-v1')
# Original degree-three certificate initial_requested_bytes, never the retained
# candidate's empty-shell allocation. Pin the complete accepted evidence file.
BUDGETS = {
    ('nonlinear_bytes', 42001): (277929, '005-certificate-nonlinear_bytes-n8000-m250-b64-d3-s42001', '8efd0ec0205a12f428bac6f82530b31d8135c295eea2f92275027b9273213aae'),
    ('nonlinear_bytes', 42002): (277929, '020-certificate-nonlinear_bytes-n8000-m250-b64-d3-s42002', 'ed3d2b89164bcb39a060da2cc062ccca5df2cbfda66c990f52b4107c6dbac046'),
    ('nonlinear_bytes', 42003): (277929, '031-certificate-nonlinear_bytes-n8000-m250-b64-d3-s42003', 'e5f51a117b38bb60395b237b1d4fc8d26374eef328f3fa43e3d6adbd0beb9d59'),
    ('psl', 42001): (69665, '008-certificate-psl-n8000-m250-b64-d3-s42001', 'ea0d00bb913a2c5a465aaf008ac60c85b434f12873de7f60d1dff8acb5ab0182'),
    ('psl', 42002): (70009, '017-certificate-psl-n8000-m250-b64-d3-s42002', '11d0ffbacebc3c730a821afda2ac6869e2314178f7376939874604249bd87197'),
    ('psl', 42003): (69529, '034-certificate-psl-n8000-m250-b64-d3-s42003', '735f8265f99fa50dccde0fce1765ff418bf06dce33c424cfba7df9791ab907e3'),
    ('random_bytes', 42001): (2961905, '011-certificate-random_bytes-n8000-m250-b64-d3-s42001', '80b6ee731d5bb7d0632a1187de0428baa324f757bc9fabc20f3a39f6485f49e2'),
    ('random_bytes', 42002): (2961905, '014-certificate-random_bytes-n8000-m250-b64-d3-s42002', 'a4354a2da7a46b9e07b3ab1cccba5c2703a15d4c03f2876b99dbc90dacd94d21'),
    ('random_bytes', 42003): (2961905, '037-certificate-random_bytes-n8000-m250-b64-d3-s42003', '28c845b3e64868debcfc192d8f27ce47c7199e374f4d730cf4c67179cb9b25d3'),
}
SOURCES = tuple('bench/relational/' + name for name in (
    'research_stable_generator_bench.cpp', 'research_stable_generator_membership.h',
    'research_stable_generator_tests.h', 'research_cold_key_store.h', 'research_cold_key_store_tests.h',
    'research_retained_learned_membership.cpp', 'research_retained_learned_membership.h',
    'research_retained_learned_membership_tests.h', 'research_learned_membership.h',
    'research_learned_membership_tests.h', 'research_learned_key_model.h',
    'research_arbitrary_key_base.h', 'run_stable_generator_cost.py', 'run_learned_disk_simulation.py',
))
XXHASH = Path('/usr/include/xxhash.h')


def read(path: Path) -> dict:
    return json.loads(path.read_text())


def config(dataset: str, seed: int, profile: str, mutations: int = 1000) -> dict:
    return dict(entries=8000, mutations=mutations, merge_every=250, block_entries=64,
                max_key_bytes=4096, candidate_radius=2, lookups_per_update=9, seed=seed,
                degree=3, dataset=dataset, profile=profile, owned_byte_budget=BUDGETS[(dataset, seed)][0])


def matrix() -> list[dict]:
    cases = []
    for index, seed in enumerate(SEEDS):
        datasets = DATASETS if index % 2 == 0 else tuple(reversed(DATASETS))
        profiles = PROFILES if index % 2 == 0 else tuple(reversed(PROFILES))
        cases.extend(config(dataset, seed, profile) for dataset in datasets for profile in profiles)
    cases.extend(config('nonlinear_bytes', seed, profile, 16000) for seed in SEEDS for profile in PROFILES)
    return cases


def case_name(index: int, case: dict) -> str:
    return (f"{index:03d}-{case['dataset']}-n{case['entries']}-u{case['mutations']}"
            f"-{case['profile']}-s{case['seed']}")


def argv_for(binary: Path, case: dict, corpus: Path, scratch: Path, output: Path) -> list[str]:
    argv = [str(binary)]
    for key, value in case.items():
        argv.extend(('--' + key.replace('_', '-'), str(value)))
    return argv + ['--queries', '100000', '--corpus', str(corpus), '--scratch-root', str(scratch), '--output', str(output)]


def budget_references() -> list[dict]:
    status = read(BUDGET_ROOT/'status.json')
    if status.get('status') != 'PASS' or status.get('completed_cases') != 39:
        raise RuntimeError('Original budget reference campaign is not complete PASS')
    references = []
    for (dataset, seed), (budget, run_id, expected_hash) in BUDGETS.items():
        path = BUDGET_ROOT/run_id/'accepted.json'
        if base.sha256(path) != expected_hash:
            raise RuntimeError(f'Pinned budget evidence changed: {path}')
        accepted = read(path)
        expected = dict(entries=8000, mutations=1000, queries=100000, merge_every=250,
                        block_entries=64, max_key_bytes=4096, candidate_radius=2,
                        lookups_per_update=9, seed=seed, degree=3, dataset=dataset, method='certificate')
        if accepted['config'] != expected or accepted['result']['config'] != expected:
            raise RuntimeError('Pinned budget source configuration drift')
        result = accepted['result']
        if result['status'] != 'PASS' or result['memory']['initial_requested_bytes'] != budget:
            raise RuntimeError('Pinned initial model ownership budget drift')
        references.append(dict(dataset=dataset, seed=seed, owned_byte_budget=budget,
                               original_path=str(path), sha256=expected_hash,
                               field='result.memory.initial_requested_bytes', source_config=expected))
    return references


def validate_result(result: dict, case: dict) -> None:
    if result.get('status') != 'PASS' or result.get('config') != case:
        raise RuntimeError('Harness failure or configuration drift')
    for field in ('source_trace_fnv1a64', 'query_trace_fnv1a64'):
        base.validate_digest(result.get(field), field)
    correctness = result.get('correctness', {})
    if correctness.get('false_positives') != 0 or correctness.get('final_disk_validation') != 'PASS' or correctness.get('shared_mutation_io_identical') is not True:
        raise RuntimeError('Harness correctness/shared-mutation qualification failed')
    if result.get('stable_first') != (case['seed'] % 2 == 0):
        raise RuntimeError('Paired execution order drift')
    direct, stable = result['direct'], result['stable']
    for arm_name, arm in (('direct', direct), ('stable', stable)):
        if arm['method'] != arm_name or arm['queries'] != case['mutations'] * case['lookups_per_update']:
            raise RuntimeError('Paired method/query count drift')
        if arm.get('owned_scratch_removed') is not True:
            raise RuntimeError('Harness did not confirm exact owned scratch cleanup')
        if not 0 <= arm['certified_queries'] <= arm['queries'] or not 0 <= arm['final_certified'] <= case['entries']:
            raise RuntimeError('Invalid exact-positive proof counts')
        for metric, value in base.scalars(arm).items():
            if value < 0:
                raise RuntimeError(f'Negative measurement: {arm_name}.{metric}')
        for unit in ('read_ops', 'read_bytes', 'write_ops', 'write_bytes', 'sync_ops'):
            io = arm['io']
            if io['training_plus_kernel'][unit] != sum(io[phase][unit] for phase in ('training', 'query', 'mutation')):
                raise RuntimeError('Actual I/O phase totals do not reconcile')
        if not math.isclose(arm['seconds']['training_plus_kernel'], arm['seconds']['training']+arm['seconds']['kernel'], rel_tol=1e-10, abs_tol=1e-10):
            raise RuntimeError('Training-inclusive elapsed time does not reconcile')
    if direct['certified_queries'] != 0 or direct['memory']['peak_model_bytes'] != 0:
        raise RuntimeError('Direct control unexpectedly used a model')
    for field in ('initial_model_bytes', 'final_model_bytes', 'peak_model_bytes',
                  'initial_model_usable_bytes', 'peak_model_usable_bytes'):
        if stable['memory'][field] > case['owned_byte_budget']:
            raise RuntimeError(f'Fixed model budget exceeded: {field}')
    for phase in ('shared_setup', 'mutation'):
        if direct['io'][phase] != stable['io'][phase]:
            raise RuntimeError(f'Shared actual disk work drift: {phase}')
    if direct['disk_bytes'] != stable['disk_bytes'] or direct['memory']['shared_router_bytes'] != stable['memory']['shared_router_bytes']:
        raise RuntimeError('Paired physical layout/routing memory drift')
    for field in ('read_ops', 'read_bytes'):
        if stable['io']['query'][field] > direct['io']['query'][field]:
            raise RuntimeError('Certified-query fallback issued more reads than the identical direct queries')


def validate_trace_pairing(record: dict, previous: list[dict]) -> None:
    for other in previous:
        keys = set(record['config']) - {'profile'}
        if all(record['config'][key] == other['config'][key] for key in keys):
            if record['result']['source_trace_fnv1a64'] != other['result']['source_trace_fnv1a64']:
                raise RuntimeError('Mutation/source trace changed between query profiles')


def summarize(records: list[dict]) -> dict:
    groups = defaultdict(list)
    for record in records:
        # Budgets are explicitly per-seed original allocations. Preserve their
        # values while aggregating all three seeds for the same workload point.
        grouping = {k:v for k,v in record['config'].items() if k not in ('seed', 'owned_byte_budget')}
        groups[json.dumps(grouping, sort_keys=True)].append(record)
    summaries = []
    for key, members in groups.items():
        metrics = defaultdict(list)
        for member in members:
            for field, value in base.scalars(member['result']).items():metrics['harness.'+field].append(value)
            for field, value in base.scalars(member['resource_usage']).items():metrics['process.'+field].append(value)
            metrics['runner.elapsed_seconds'].append(member['elapsed_seconds'])
        summaries.append(dict(config=json.loads(key),seeds=[m['config']['seed'] for m in members],
                              budgets_by_seed={str(m['config']['seed']):m['config']['owned_byte_budget'] for m in members},
                              run_ids=[m['run_id'] for m in members],
                              metrics={k:base.statistics_for(v) for k,v in sorted(metrics.items())}))
    return dict(schema='stable-generator-cold-cost-summary-v1',status='PASS',generated_utc=base.utc(),
                completed_cases=len(records),paired_arms=2*len(records),groups=summaries,
                limitations=[
                    'Actual serial O_DIRECT scratch-file I/O, not native Axiom/FK throughput, concurrency or recovery qualification.',
                    'O_DIRECT bypasses the OS data cache, not device/controller caches; no device-cache clearing is performed.',
                    'Full-key disk identity verification and synchronous parent mutations are shared by both arms.',
                    'Model fitting and its actual source disk scan are charged in training-plus-kernel totals; common database file setup is reported separately.',
                    'The pinned byte budget governs resident model ownership, including reported allocator usable bytes; transient build/source peaks are separately reported.',
                    'The resident hash/offset/page router is shared fixture machinery with its actual memory reported; it is not the native Axiom index.',
                    'The candidate keeps stable generator coordinates and does not periodically retrain; merge_every retains the established recent-hot window definition.',
                    'All three seeds are reported; budget differences for PSL come only from original per-seed model ownership.',
                    'Standalone success does not establish a compact general-purpose arbitrary-key accelerator or complete relational product readiness.',
                ])


def main() -> int:
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary',type=Path,required=True)
    parser.add_argument('--build-manifest',type=Path,required=True)
    parser.add_argument('--output-root',type=Path,required=True)
    parser.add_argument('--scratch-root',type=Path,required=True)
    args=parser.parse_args()
    if os.environ.get('MALLOC_ARENA_MAX')!='16':
        raise RuntimeError('This fixture requires the established MALLOC_ARENA_MAX=16')
    repository=Path(__file__).resolve().parents[2]
    original_binary=args.binary.resolve(strict=True)
    build_path=args.build_manifest.resolve(strict=True)
    scratch=args.scratch_root.resolve()
    if scratch.parent!=Path('/mnt/nvme1').resolve() or not scratch.name.startswith('axiom-stable-generator-cost.'):
        raise RuntimeError('Scratch must be a new axiom-stable-generator-cost.TIMESTAMP directory directly below /mnt/nvme1')
    if scratch.exists() or scratch.is_symlink():
        raise RuntimeError('Refusing to use an existing scratch path')
    references=budget_references()
    binary_hash=base.sha256(original_binary)
    build=read(build_path)
    release=[item for item in build.get('builds',[]) if item.get('binary_sha256')==binary_hash]
    if len(release)!=1 or not release[0].get('command'):
        raise RuntimeError('Qualified binary does not match exactly one recorded build command')
    source_hashes={name:base.sha256(repository/name) for name in SOURCES}
    for name, expected in source_hashes.items():
        if name.endswith(('.cpp','.h')) and build.get('source_sha256',{}).get(name)!=expected:
            raise RuntimeError(f'Native source differs from qualified build: {name}')
    if not build.get('compiler'):
        raise RuntimeError('Compiler identity must be present in the build manifest')
    if build.get('xxhash_header_sha256') != base.sha256(XXHASH):
        raise RuntimeError('Installed XXH64 header differs from the qualified build')
    if build.get('allocator_env', {}).get('MALLOC_ARENA_MAX') != '16':
        raise RuntimeError('Qualified allocator environment differs from the required profile')
    output=args.output_root.resolve();output.mkdir(parents=True,exist_ok=True)
    if any(output.iterdir()):raise RuntimeError('Refusing to overwrite a nonempty output packet')
    sealed=output/'sealed-inputs';sealed.mkdir()
    binary=sealed/'research_stable_generator_bench';shutil.copy2(original_binary,binary)
    shutil.copy2(build_path,sealed/'build-manifest.json')
    for name in SOURCES:
        target=sealed/name;target.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(repository/name,target)
    external=sealed/'external';external.mkdir();shutil.copy2(XXHASH,external/'xxhash.h')
    xxhash_identity=dict(original_path=str(XXHASH),sha256=base.sha256(external/'xxhash.h'),
                         package=base.checked_capture(['dpkg-query','-W','-f=${Package}\t${Version}\n','libxxhash-dev']))
    data=sealed/'data';data.mkdir()
    corpus=data/'public_suffix_list.dat';license_path=data/'publicsuffix-copyright'
    shutil.copy2(base.DEFAULT_CORPUS,corpus);shutil.copy2(base.DEFAULT_CORPUS_LICENSE,license_path)
    original_corpus=read(BUDGET_ROOT/'manifest.json')['identity']['corpus']
    if base.sha256(corpus)!=original_corpus['sha256'] or base.sha256(license_path)!=original_corpus['license_sha256']:
        raise RuntimeError('PSL corpus/license differ from the original budget-reference campaign')
    corpus_rows=[line for line in corpus.read_bytes().splitlines() if line.strip() and not line.lstrip().startswith(b'//')]
    cases=matrix();required=max(c['entries']+c['mutations'] for c in cases if c['dataset']=='psl')
    if len(corpus_rows)!=len(set(corpus_rows)) or len(corpus_rows)<required or max(map(len,corpus_rows))>4096:
        raise RuntimeError('PSL literal-rule corpus violates the sealed fixture contract')
    budget_dir=sealed/'budget-references';budget_dir.mkdir()
    for reference in references:
        target=budget_dir/f"{reference['dataset']}-{reference['seed']}.json"
        shutil.copy2(reference['original_path'],target)
        if base.sha256(target)!=reference['sha256']:raise RuntimeError('Budget reference changed while sealing')
    scratch.mkdir(mode=0o700)
    stat=scratch.stat();scratch_identity=dict(path=str(scratch),device=stat.st_dev,inode=stat.st_ino)
    manifest=dict(schema='stable-generator-cold-cost-manifest-v1',created_utc=base.utc(),matrix=cases,
        identity=dict(binary_sha256=binary_hash,original_binary=str(original_binary),sources=source_hashes,
                      build_manifest_sha256=base.sha256(sealed/'build-manifest.json'),xxhash=xxhash_identity,
                      corpus_sha256=base.sha256(corpus),corpus_license_sha256=base.sha256(license_path)),
        budget_references=references,budget_contract='Original degree3 certificate initial_requested_bytes for each dataset/seed; unchanged for both profiles and both mutation lengths. Resident requested and usable model bytes must remain within that amount.',
        compiler_and_flags=release[0],compiler_identity=build['compiler'],
        corpus=dict(upstream='https://publicsuffix.org/',license='MPL-2.0',distinct_literal_rules=len(corpus_rows),
                    parsing='Drop comments and blanks only; preserve literal bytes, wildcard and exception markers.'),
        scratch=scratch_identity,runner=base.process_identity(os.getpid()),host=base.host_metadata(repository),
        external_exclusive_lock_required=base.LOCK_PATH,engine_configuration_changed=False,
        internal_source_fixture_queries=100000,actual_FK_probes_per_update=9,
        study_scope='Actual paired serial cold-record I/O and synchronous parent updates; not a native engine benchmark.')
    base.write_json(output/'manifest.json',manifest,immutable=True)
    current=dict(state='RUNNING',started_utc=base.utc(),runner=base.process_identity(os.getpid()),total_cases=len(cases),completed_cases=0,scratch=scratch_identity)
    base.write_json(output/'status.json',current);records=[]
    time_format=('{"peak_rss_kib":%M,"user_cpu_seconds":%U,"system_cpu_seconds":%S,"elapsed_seconds":%e,'
                 '"major_faults":%F,"minor_faults":%R,"voluntary_context_switches":%w,"involuntary_context_switches":%c,"exit_code":%x}')
    try:
        for index,case in enumerate(cases):
            if base.sha256(binary)!=binary_hash or base.sha256(corpus)!=manifest['identity']['corpus_sha256']:
                raise RuntimeError('Sealed executable/corpus changed')
            for name,expected in source_hashes.items():
                if base.sha256(sealed/name)!=expected:raise RuntimeError(f'Sealed source changed: {name}')
            if base.sha256(external/'xxhash.h')!=xxhash_identity['sha256']:raise RuntimeError('Sealed hash implementation changed')
            run_id=case_name(index,case);run_dir=output/run_id;run_dir.mkdir()
            result_path=run_dir/'result.json';usage_path=run_dir/'resource-usage.json'
            harness=argv_for(binary,case,corpus,scratch,result_path)
            command=['/usr/bin/time','-f',time_format,'-o',str(usage_path),*harness]
            base.write_json(run_dir/'manifest.json',dict(run_id=run_id,config=case,created_utc=base.utc(),command=command,binary_sha256=binary_hash),immutable=True)
            before=time.monotonic()
            with (run_dir/'stdout.log').open('x') as stdout,(run_dir/'stderr.log').open('x') as stderr:
                process=subprocess.Popen(command,cwd=sealed,stdout=stdout,stderr=stderr)
                current.update(current_run_id=run_id,current_config=case,current_started_utc=base.utc(),current_process=base.process_identity(process.pid))
                base.write_json(output/'status.json',current)
                print(json.dumps(dict(event='case_started',run_id=run_id,index=index+1,total=len(cases),pid=process.pid)),flush=True)
                last_status=last_progress=time.monotonic()
                while process.poll() is None:
                    time.sleep(.25);now=time.monotonic()
                    if now-last_status>=2:
                        current.update(current_process=base.process_identity(process.pid),current_elapsed_seconds=now-before,updated_utc=base.utc())
                        base.write_json(output/'status.json',current);last_status=now
                    if now-last_progress>=40:
                        print(json.dumps(dict(event='case_progress',run_id=run_id,elapsed_seconds=now-before)),flush=True);last_progress=now
            elapsed=time.monotonic()-before
            if process.returncode:raise RuntimeError(f"{run_id} exited {process.returncode}; see {run_dir/'stderr.log'}")
            result=read(result_path);usage=read(usage_path)
            if usage.get('exit_code')!=0:raise RuntimeError('Nonzero process time receipt')
            validate_result(result,case)
            for arm in ('direct','stable'):
                owned=scratch/f"{case['dataset']}-{case['mutations']}-{case['seed']}-{case['profile']}-{arm}.dat"
                if owned.exists() or owned.is_symlink():raise RuntimeError(f'Harness left its scratch record file: {owned}')
            record=dict(run_id=run_id,config=case,result=result,resource_usage=usage,elapsed_seconds=elapsed)
            validate_trace_pairing(record,records);records.append(record)
            base.write_json(run_dir/'accepted.json',record,immutable=True)
            current.update(completed_cases=len(records),last_completed_run_id=run_id,updated_utc=base.utc())
            base.write_json(output/'status.json',current)
            print(json.dumps(dict(event='case_complete',run_id=run_id,status='PASS',elapsed_seconds=elapsed)),flush=True)
        summary=summarize(records);base.write_json(output/'summary.json',summary,immutable=True)
        stat=scratch.stat()
        if (stat.st_dev,stat.st_ino)!=(scratch_identity['device'],scratch_identity['inode']):
            raise RuntimeError('Owned scratch directory identity changed; refusing cleanup')
        scratch.rmdir()  # Only this run's empty directory; never recursive deletion.
        current.update(state='COMPLETE',status='PASS',finished_utc=base.utc(),current_run_id=None,current_process=None,
                       owned_scratch_directory_removed=True,summary=str(output/'summary.json'))
        base.write_json(output/'status.json',current)
        print(json.dumps(dict(event='complete',status='PASS',cases=len(records),summary=str(output/'summary.json'))),flush=True)
        return 0
    except BaseException as error:
        current.update(state='FAILED',status='FAIL',finished_utc=base.utc(),error=repr(error))
        base.write_json(output/'status.json',current)
        raise


if __name__=='__main__':
    sys.exit(main())
