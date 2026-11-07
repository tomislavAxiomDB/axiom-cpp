#!/usr/bin/env python3
"""Build and measure one RSS diagnostic endpoint with verified engine provenance.

Run inside a tracked service, after representative benchmarks and required gates:

  systemd-run --user --unit=axiom-ycsb-eval-static-rss-COMMIT \
    python3 bench/bisect_ycsb_rss_verified.py --repo /path/to/axiom \
    --commit COMMIT --output /fresh/endpoint --baseline-plan /retained/a1b/plan.json \
    --namespace axiom-rss-COMMIT --unit axiom-ycsb-eval-static-rss-COMMIT.service \
    --reference-build /retained/ycsb-build --cmake-args-file /retained/cmake-args.txt

This performs a 200M-record load and one operation by default, followed by the
runner's read/reopen and whole-device reset checks. It is a diagnostic, never a
representative throughput result. The only source overlay is the exact pre-open
configuration guard; historical shutdown behavior is preserved. Use a fresh
--output for every endpoint. Every run starts and ends with an empty raw pool;
preserving prior database namespaces is forbidden. Historical populated-pool
measurements cannot establish an equal-start memory comparison.
The formatter is built and sealed with the endpoint. --formatter-manifest may
instead select an independently qualified compatible formatter.
The original historical bisect script/results are not modified or reused.
"""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

import build_ycsb_verified as builder
import summarize_catalog_memory
import summarize_ycsb_memory


GUARD = '''  std::string effective_configuration = config_line.str();
  effective_configuration.pop_back();  // The comparison excludes the log newline.
  const std::string expected_configuration =
      props_->GetProperty("axiom.expected_configuration", "");
  if (!expected_configuration.empty() &&
      effective_configuration != expected_configuration) {
    // Reject drift before mounting the pool or creating any database files.
    throw std::invalid_argument(
        "Axiom configuration mismatch before database open\\nexpected: " +
        expected_configuration + "\\nactual: " + effective_configuration);
  }
'''
ANCHOR = '  std::cerr << config_line.str();\n'
ADAPTER = Path('third_party/YCSB-cpp/axiom/axiom_db.cc')


def add_preopen_guard(text):
    """Return the exact overlay or fail closed on an unfamiliar/ambiguous Init."""
    start = 'void AxiomDB::Init() {'
    end = 'void AxiomDB::Cleanup() {'
    if text.count(start) != 1 or text.count(end) != 1:
        raise ValueError('ambiguous AxiomDB initialization boundaries')
    begin = text.index(start)
    finish = text.index(end)
    if finish <= begin:
        raise ValueError('unexpected AxiomDB initialization order')
    init = text[begin:finish]
    if init.count(ANCHOR) != 1 or init.count('  std::ostringstream config_line;\n') != 1:
        raise ValueError('ambiguous effective-configuration emission')
    location = init.index(ANCHOR)
    open_db = 'db_ = std::make_unique<axiom::Database>(c);'
    if init.count(open_db) != 1 or init.index(open_db) < location:
        raise ValueError('configuration guard must precede database creation')
    if 'axiom::storage::Mount' in init[:location]:
        raise ValueError('configuration guard would follow a pool mount')
    if 'axiom.expected_configuration' in text:
        if text.count(GUARD) == 1 and init.count(GUARD + ANCHOR) == 1:
            return text
        raise ValueError('existing configuration guard is not the qualified guard')
    return text[:begin] + init.replace(ANCHOR, GUARD + ANCHOR) + text[finish:]


def check_service(unit):
    pid = subprocess.check_output(
        ['systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value'], text=True).strip()
    if not pid.isdigit() or int(pid) == 0:
        raise RuntimeError('endpoint must run inside the named active systemd unit')
    if Path('/proc/self/cgroup').read_text() != Path('/proc', pid, 'cgroup').read_text():
        raise RuntimeError('endpoint controller is outside the named service cgroup')
    return int(pid)


def summarize_endpoint(output, compare_catalog=None):
    packet = output / 'run'
    summary = json.loads((packet / 'summary.json').read_text())
    status = json.loads((packet / 'run-status.json').read_text())
    if summary.get('state') != 'PASS' or status.get('state') != 'PASS':
        raise RuntimeError('endpoint lifecycle did not pass')
    catalog = summarize_catalog_memory.summarize(packet / 'catalog-before.json')
    result = {'state': 'PASS', 'kind': 'diagnostic-load',
              'peak_rss_kib': summary['peak_rss_kib'], 'phases': summary['phases'],
              'memory_observations': summarize_ycsb_memory.summarize(packet / 'run.log'),
              'catalog_before': catalog, 'summary': str(packet / 'summary.json'),
              'build_manifest': str(output / 'build/build-manifest.json')}
    if compare_catalog:
        other = summarize_catalog_memory.summarize(compare_catalog)
        result['comparison_catalog'] = other
        result['comparison_catalog_match'] = catalog['nodes_sha256'] == other['nodes_sha256']
        if not result['comparison_catalog_match']:
            result['state'] = 'INCOMPARABLE'
    builder.write_json(output / 'endpoint-result.json', result)
    if result['state'] != 'PASS':
        raise RuntimeError('retained catalog population differs; endpoint comparison rejected')
    return result


def endpoint_commands(args, output, source, tools_dir):
    build = [sys.executable, tools_dir / 'build_ycsb_verified.py', '--source', source,
        '--output', output / 'build', '--reference-build', args.reference_build.resolve(),
        '--cmake-args-file', args.cmake_args_file.resolve(),
        '--jobs', args.jobs, '--lock', args.lock.resolve()]
    if args.namespace_helper_source:
        build += ['--namespace-helper-source', args.namespace_helper_source.resolve()]
    formatter = (args.formatter_manifest.resolve() if args.formatter_manifest
                 else output / 'build/formatter-manifest.json')
    run = [sys.executable, tools_dir / 'run_ycsb_verified.py', '--build', output / 'build',
        '--baseline-plan', args.baseline_plan.resolve(), '--out', output / 'run',
        '--namespace', args.namespace, '--unit', args.unit, '--support-root', args.support_root.resolve(),
        '--formatter-manifest', formatter, '--lock', args.lock.resolve(),
        '--diagnostic-load-records', args.diagnostic_load_records]
    return build, run


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--commit', required=True)
    parser.add_argument('--repo', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--baseline-plan', type=Path, required=True)
    parser.add_argument('--namespace', required=True)
    parser.add_argument('--unit', required=True)
    parser.add_argument('--reference-build', type=Path, required=True)
    parser.add_argument('--cmake-args-file', type=Path, required=True)
    parser.add_argument('--namespace-helper-source', type=Path)
    parser.add_argument('--formatter-manifest', type=Path,
                        help='optional compatible override; defaults to the freshly built formatter')
    parser.add_argument('--support-root', type=Path, default=Path('/mnt/nvme1/axiom-pressure-service.20261020'))
    parser.add_argument('--lock', type=Path, default=Path('/mnt/nvme1/.axiom-benchmark.lock'))
    parser.add_argument('--diagnostic-load-records', type=int, default=200_000_000)
    parser.add_argument('--jobs', type=int, default=32)
    args = parser.parse_args()
    if not re.fullmatch(r'axiom-[A-Za-z0-9._-]+', args.namespace):
        parser.error('namespace must be an explicit axiom-* child name')
    if args.jobs < 1 or args.diagnostic_load_records <= 0:
        parser.error('jobs and diagnostic record count must be positive')
    output = args.output.resolve()
    source = output / 'src'
    repo = args.repo.resolve()
    commit = subprocess.check_output(['git', '-C', str(repo), 'rev-parse', '--verify',
                                      args.commit + '^{commit}'], text=True).strip()
    if not re.fullmatch(r'[0-9a-f]{40}', commit):
        raise ValueError('commit did not resolve to a full object identity')
    service_pid = check_service(args.unit)
    output.mkdir(parents=True, exist_ok=False)
    state = {'state': 'RUNNING', 'started_utc': builder.utc(), 'unit': args.unit,
             'service_pid': service_pid, 'controller_pid': os.getpid(), 'commit': commit}
    status_path = output / 'endpoint-status.json'
    def save():
        builder.write_json(status_path, state)
    def run(stage, argv):
        state['stage'] = stage
        save()
        command = list(map(str, argv))
        builder.write_json(output / (stage + '-command.json'), command)
        with (output / (stage + '.log')).open('x') as log:
            subprocess.run(command, cwd=output, stdout=log, stderr=subprocess.STDOUT, check=True)
    with (output / 'tracked-service.status').open('x') as tracked:
        for key, value in {**state, 'result_dir': output, 'service_scope': 'user'}.items():
            tracked.write(f'{key}={value}\n')
    save()
    try:
        run('worktree', ['git', '-C', repo, 'worktree', 'add', '--detach', source, commit])
        adapter = source / ADAPTER
        original = adapter.read_text()
        updated = add_preopen_guard(original)
        if updated != original:
            adapter.write_text(updated)
        changed = subprocess.check_output(['git', '-C', str(source), 'diff', '--name-only'], text=True).splitlines()
        if changed not in ([], [str(ADAPTER)]):
            raise RuntimeError('endpoint overlay changed more than the pre-open guard')
        patch = subprocess.check_output(['git', '-C', str(source), 'diff', '--', str(ADAPTER)])
        patch_path = output / 'preopen-guard.patch'
        patch_path.write_bytes(patch)
        builder.write_json(output / 'source-provenance.json', {
            'base_commit': commit, 'source': str(source), 'guard_added': updated != original,
            'overlay_path': str(patch_path), 'overlay_sha256': builder.digest(patch_path),
            'adapter_sha256': builder.digest(adapter),
            'overlay_scope': 'only exact expected_configuration guard; no shutdown or engine changes'})
        tools_dir = Path(__file__).resolve().parent
        build_command, run_command = endpoint_commands(args, output, source, tools_dir)
        run('build', build_command)
        run('run', run_command)
        result = summarize_endpoint(output)
        state.update(state='PASS', stage='complete', peak_rss_kib=result['peak_rss_kib'])
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        raise
    finally:
        state['finished_utc'] = builder.utc()
        save()
        with (output / 'tracked-service.status').open('a') as tracked:
            tracked.write('state=' + ('EXITED' if state['state'] == 'PASS' else 'FAILED') + '\n')
            tracked.write('finished_utc=' + state['finished_utc'] + '\n')
    print(json.dumps(state), flush=True)


if __name__ == '__main__':
    main()
