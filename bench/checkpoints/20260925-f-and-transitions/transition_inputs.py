#!/usr/bin/env python3
"""Frozen transition schedules and narrowly adapted qualified raw-device runner."""
import pathlib

F_ROOT = pathlib.Path('/home/ubuntu/axiom-f-sharing.20260925.a0yqq3lt')
SCHEDULE = 'C:300000,A:300000,E:300000,M1:300000,C:300000'
SEED = 20260925
INSERT_BUDGET = 1000000000


def replace_once(text, before, after):
    if text.count(before) != 1:
        raise ValueError('runner anchor changed: ' + before[:100])
    return text.replace(before, after)


def axiom_runner():
    text = (F_ROOT / 'runs/F-off/runner.sh').read_text()
    text = replace_once(text, '[[ $workload == F ]] || fail unrequested-workload',
                        '[[ $workload == T3 ]] || fail unrequested-workload')
    text = replace_once(text, '    M1) source_run=',
                        '    T3) source_run=$study/runs/axiom-F.nRaQBQ8B; operations=0\n'
                        '        distribution=zipfian; reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1 ;;\n'
                        '    M1) source_run=')
    text = replace_once(text, '    -s -load -run)',
                        f'    -p phase.schedule={SCHEDULE} -p phase.seed={SEED} -p phase.insert_budget={INSERT_BUDGET}\n'
                        '    -p phase.sample_ms=1000 -p "phase.output=$result/phases.jsonl"\n'
                        '    -s -load -run)')
    old = ('python3 "$result/validate.py" axiom "$workload" "$operations" run.log --records "$records" '
           '--telemetry --wal-disabled --axiom-rolling-bottom --axiom-target-fpr 0.025 "${cache_validation[@]}" '
           '--axiom-memtable-bytes 11960320 --axiom-memtable-pipeline-budget-bytes 637534208')
    new = (f'python3 "$result/validate_phases.py" "$result" --engine axiom --records "$records" '
           f'--clients 96 --schedule {SCHEDULE} "${{cache_validation[@]}}"')
    text = replace_once(text, old, new)
    text = replace_once(text, 'cache_validation+=(--axiom-cache-share-pipeline)', 'cache_validation+=(--sharing)')
    text = replace_once(text, 'sha256sum shared-cache.json run.log',
                        'sha256sum phases.jsonl shared-cache.json run.log')
    return text


def splinter_runner():
    source = pathlib.Path('/home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed/runner.sh')
    text = source.read_text()
    text = replace_once(text, '$unit == axiom-ycsb-eval-splinter-mixed-*.service',
                        '$unit == axiom-ycsb-eval-static-phases-*.service')
    text = replace_once(text, '$campaign_root == "$result" && $workload == M1',
                        '$campaign_root == "$result" && $workload == T3')
    text = replace_once(text, '[[ $records == 5000000000 || $records == 10000000 ]]',
                        '[[ $records == 5000000000 ]]')
    start = text.index('if [[ $records == 5000000000 ]]; then\n')
    end = text.index('\nfi\n', start) + len('\nfi\n')
    text = text[:start] + ('sha256sum -c qualification.sha256\n'
                           'python3 -c \'import json; assert json.load(open("qualification-result.json"))["state"] == "QUALIFIED"\'\n') + text[end:]
    text = replace_once(text, '    M1) operations=',
                        '    T3) operations=0; distribution=zipfian; reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1 ;;\n'
                        '    M1) operations=')
    text = replace_once(text, '-p loadthreadcount=20 ', '-p loadthreadcount=16 ')
    text = replace_once(text, '-p splinterdb.open_existing=false -s -load -run)',
                        f'-p splinterdb.open_existing=false -p phase.schedule={SCHEDULE} -p phase.seed={SEED}\n'
                        f'    -p phase.insert_budget={INSERT_BUDGET} -p phase.sample_ms=1000\n'
                        '    -p "phase.output=$result/phases.jsonl" -s -load -run)')
    text = replace_once(text,
                        'python3 "$result/validate.py" "$workload" run.log --telemetry --wal-disabled "${qualification_args[@]}"',
                        f'python3 "$result/validate_phases.py" "$result" --engine splinter --records "$records" --clients 96 --schedule {SCHEDULE}')
    text = replace_once(text, 'sha256sum run.log time.log command.txt',
                        'sha256sum phases.jsonl tracked-service.status run.log time.log command.txt')
    return text


def rocks_runner(campaign):
    source = pathlib.Path('/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S/runner.sh')
    text = source.read_text()
    # Campaign construction, rather than this runner, owns all launches.
    start = text.index('if [[ ${1:-} == --launch ]]; then\n')
    end = text.index('[[ ${1:-} == --inside && $# == 3', start)
    text = text[:start] + text[end:]
    text = replace_once(text, 'study=/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe',
                        'study=' + str(campaign))
    text = text.replace('axiom-ycsb-eval-rocks-mixed-*.service', 'axiom-ycsb-eval-static-phases-*.service')
    text = replace_once(text, 'sha256sum -c "$study/provenance/binaries.sha256"',
                        'sha256sum -c input.sha256\npython3 "$result/check_phase_predecessor.py" "$result"')
    text = replace_once(text, '    M1) p_read=', '    T3) p_read=0.5; p_update=0.2; p_insert=0.1; p_scan=0.1; p_rmw=0.1 ;;\n    M1) p_read=')
    text = replace_once(text, 'status=$result/tracked-service.status\n{',
                        '[[ $engine == rocks && $letter == T3 && $records == 5000000000 && $operations == 0 ]] || fail unrequested-arm\n'
                        'status=$result/tracked-service.status\n{')
    text = replace_once(text, 'command+=(-s -load -run)',
                        f'command+=(-p phase.schedule={SCHEDULE} -p phase.seed={SEED} -p phase.insert_budget={INSERT_BUDGET}\n'
                        '    -p phase.sample_ms=1000 -p "phase.output=$result/phases.jsonl" -s -load -run)')
    text = replace_once(text, 'python3 validate.py "$engine" "$letter" "$operations" run.log --records "$records" --telemetry --wal-disabled',
                        f'python3 validate_phases.py "$result" --engine rocks --records "$records" --clients 96 --schedule {SCHEDULE}')
    text = replace_once(text, "if [[ $recent == *'Run threads:'* || $recent == *'[READ: Count='* || $recent == *'[SCAN: Count='* ]];",
                        "if [[ $recent == *'PHASE_RUN_STARTED'* ]];")
    text = replace_once(text, "if [[ $recent == *'Run runtime(sec):'* ]];", "if [[ $recent == *'PHASE_COMPLETE'* ]];")
    text = replace_once(text, "{\n    printf 'state=EXITED\\nexit=%s\\nvalidation=%s\\nfinished_utc=%s\\n'",
                        '[[ $(stat -c \'%U:%G %a\' "$raw") == \'root:disk 660\' ]] || fail unexpected-raw-permissions\n'
                        'printf \'permission_restore=PASS\\npermission_restore_utc=%s\\n\' "$(now)" >> "$status"\n'
                        "{\n    printf 'state=EXITED\\nexit=%s\\nvalidation=%s\\nfinished_utc=%s\\n'")
    text = replace_once(text, 'sha256sum run.log time.log command.txt environment.txt preparation.env summary.json > completed-results.sha256',
                        'sha256sum phases.jsonl tracked-service.status cpu-io-samples.tsv iostat.log '
                        'run.log time.log command.txt environment.txt preparation.env summary.json > completed-results.sha256')
    text = text.replace('sleep 60\n', 'sleep 30\nsleep 30\n')
    return text
