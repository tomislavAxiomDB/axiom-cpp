"""Reject verifier protocol drift independently of the unchanged engine profile."""
import json
from pathlib import Path
from run_range_move_verified import digest, require


def verify_parallel(plan):
    require(plan['verification_protocol'] == {'control': 1, 'candidate': 8},
            'explicit verifier protocol differs')
    spec = plan['parallel_verification']
    root = Path(spec['source'])
    manifest = json.loads(Path(spec['manifest']).read_text())
    require({str(p.relative_to(root)): digest(p) for p in root.rglob('*') if p.is_file()} == manifest,
            'parallel verifier source changed')
    result = json.loads(Path(spec['qualification']).read_text())
    require(result['state'] == 'PASS' and result['source'] == str(root) and
            result['manifest'] == manifest and result['modes'] == dict.fromkeys(('release', 'asan', 'tsan'), 'PASS'),
            'parallel verifier qualification incomplete')
    build = json.loads(Path(spec['build']).read_text())
    require(build['state'] == build['final_input_seals'] == 'PASS' and build['verification_workers'] == 8,
            'parallel harness build incomplete')
    old = json.loads(Path(build['engine_unchanged_from']).read_text())
    # Same linked libraries establish that this protocol change has no engine delta.
    old_libs = {p: h for p, h in old['inputs_sha256'].items() if p.endswith(('.a', '.so'))}
    new_libs = {p: h for p, h in build['inputs_sha256'].items() if p.endswith(('.a', '.so'))}
    require(old_libs == new_libs, 'engine or dependency libraries differ')


def verify_records(rows, workers, expected_records, argv):
    require(workers in (1, 8), 'unqualified verifier worker count')
    profile = [row for row in rows if row.get('type') == 'profile']
    require(len(profile) == 1, 'expected one effective profile')
    records = [row for row in rows if row.get('type') == 'verification']
    flags = [i for i, arg in enumerate(argv) if arg == '--verification-workers' or arg.startswith('--verification-workers=')]
    if workers == 1:
        require('verification_workers' not in profile[0] and not flags and not records,
                'historical serial verifier protocol differs')
        return
    require(len(flags) == 1 and argv[flags[0]] == '--verification-workers' and
            flags[0] + 1 < len(argv) and argv[flags[0] + 1] == str(workers),
            'parallel verification invocation differs')
    require(profile[0].get('verification_workers') == workers, 'parallel verifier effective count differs')
    expected = {'type': 'verification', 'records': expected_records, 'workers': workers,
                'snapshot': 'shared', 'coverage': 'complete-keyspace'}
    require(records == [expected, expected], 'both complete shared-snapshot models are required')
