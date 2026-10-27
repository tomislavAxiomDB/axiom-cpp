#!/usr/bin/env python3
"""Explicit native TX build after accepted E; no benchmark or automatic successor."""
import datetime
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

sys.dont_write_bytecode = True
from followup_guards import (P, R, W, TX, OUT, read, digest, require,
                             validate_tx_plan, validate_tx_predecessors,
                             verify_sources, check_reference)

BUILD = Path('/mnt/ebs-archive/axiom-durability-workload')
STATUS = P / 'native-build.json'


def main():
    state = {'state': 'PREPARING', 'steps': [],
             'qualification_reuse': str(P.parent / 'qualification-status.json'),
             'scope': 'Existing AXIOM_INSTRUMENT=0 native target and one inherited driver correctness check; no repeated full sanitizer cycle.'}
    def save():
        state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        STATUS.write_text(json.dumps(state, indent=2) + '\n')
    def run(name, argv, cwd, env=None):
        state['current'] = name
        save()
        start = time.monotonic()
        with (P / (name + '.log')).open('w') as output:
            result = subprocess.run(list(map(str, argv)), cwd=cwd, env=env,
                                    stdout=output, stderr=subprocess.STDOUT)
        state['steps'].append({'name': name, 'argv': list(map(str, argv)),
                               'returncode': result.returncode, 'seconds': time.monotonic() - start})
        save()
        require(result.returncode == 0, name + ' failed')
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        # No file creation, build, configuration change, or driver execution
        # precedes the exact completed/accepted A and E checks.
        validate_tx_predecessors()
        verify_sources()
        plan = validate_tx_plan()
        require(not STATUS.exists(), 'native build already attempted; preserve its evidence')
        binary = OUT / 'axiom-relational-mixed'
        require(not binary.exists(), 'frozen native binary already exists')
        require(OUT.is_dir(), 'qualified v32 YCSB output directory is missing')
        flags = [BUILD / 'engine/CMakeFiles/axiom_core.dir/flags.make',
                 BUILD / 'CMakeFiles/axiom-relational-mixed.dir/flags.make']
        for path in flags:
            check_reference(path)
            require(b'-DAXIOM_INSTRUMENT=0' in path.read_bytes(), 'native instrumentation profile changed')
        before_flags = {str(path): digest(path) for path in flags}
        state['compile_flags_sha256_before'] = before_flags
        try:
            state['state'] = 'BUILDING'
            save()
            # Reuse this build directory and its established compile profile.
            # No cmake -D settings, allocator changes, or new build configuration.
            run('build-native', ['cmake', '--build', BUILD, '-j4', '--target', 'axiom-relational-mixed'], W)
            require(all(digest(path) == before_flags[str(path)] for path in flags), 'native compile profile drift')
            verify_sources()
            shutil.copy2(BUILD / 'axiom-relational-mixed', binary)

            checks = P / 'native-driver-check'
            checks.mkdir()
            prior_checks = R / 'durability-driver-checks/results.json'
            check_reference(prior_checks)
            check_reference(R / 'durability-driver-checks/mixed.json')
            argv = next(item['argv'] for item in read(prior_checks) if item['name'] == 'axiom-sync').copy()
            argv[0] = str(binary)
            argv[argv.index('--db') + 1] = str(checks / 'db')
            environment = {key: value for key, value in os.environ.items() if not key.startswith('AXIOM_') and
                           key not in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
            with (checks / 'diagnostic.jsonl').open('w') as output, (checks / 'stderr.log').open('w') as errors:
                checked = subprocess.run(argv, cwd=W, env=environment, stdout=output, stderr=errors)
            require(checked.returncode == 0, 'native synchronous correctness driver failed')
            run('validate-native-driver', [sys.executable, W / 'bench/workloads/validate_relational_mixed.py',
                checks / 'diagnostic.jsonl', '--durable-transactions'], W)
            (checks / 'result.json').write_text(json.dumps({'state': 'PASS', 'argv': argv,
                'scope': 'Inherited 1185-entry correctness settings; no representative measurement.'}, indent=2) + '\n')

            # Configuration-only proof for the distinct native compile target:
            # this returns before opening the raw pool or creating a namespace.
            environment.update(plan['environment'])
            config_check = subprocess.run(plan['argv'] + ['--check-config', '1'], cwd=TX, env=environment,
                                          text=True, capture_output=True, timeout=60)
            (TX / 'build-preflight.jsonl').write_text(config_check.stdout)
            (TX / 'build-preflight.stderr').write_text(config_check.stderr)
            require(config_check.returncode == 0, 'native production configuration check failed')
            config = next(json.loads(line) for line in config_check.stdout.splitlines()
                          if json.loads(line).get('event') == 'config')
            require(config['engine_config'] == read(TX / 'snapshot_production_profile.json')['engines']['axiom'],
                    'native effective production profile drift')
            require(config['records'] == 999561142 and config['transaction_callers'] == 96 and
                    config['mixed_profile'] == read(TX / 'relational_mixed_profile.json'), 'native TX scale/mix drift')
            verify_sources()
            require(all(digest(path) == before_flags[str(path)] for path in flags), 'native flags changed during check')
            plan.update(binary_sha256=digest(binary), state='PREPARED_NOT_LAUNCHED')
            (TX / 'plan.json').write_text(json.dumps(plan, indent=2) + '\n')
            state.update(state='PASS', binary=str(binary), binary_sha256=plan['binary_sha256'],
                         core_sha256=digest(BUILD / 'engine/libaxiom_core.a'),
                         source_manifest=str(R / 'source-v32-manifest.json'),
                         qualification=str(P.parent / 'qualification-status.json'),
                         production_preflight='PASS', next='Explicit TX launch only; no automatic advancement.')
            save()
        except BaseException as error:
            state.update(state='FAILED', error=repr(error))
            save()
            raise


if __name__ == '__main__':
    main()
