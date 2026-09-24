#!/usr/bin/env python3
"""Derive mixed-profile gates from qualified competitor tools, without launch.

Exact-count replacements fail closed if an archived template changes. Native
engine flags, phase transitions, error checks and lifecycle guards stay intact.
"""
from static_campaign import replace_one
import shlex


def splinter_validator(text):
    old = 'from validate_ycsb_5b import MIX, check_telemetry, fields, require'
    if text.count(old) != 2:
        raise RuntimeError('qualified Splinter validator imports changed')
    text = text.replace(old, old + ', mixed_logical_counts')
    text = replace_one(text, 'ORDER = "ABCDEF"', 'ORDER = tuple("ABCDEF") + ("M1",)')
    text = replace_one(text, '''    require(total == operations + (counts.get("UPDATE", 0) if letter == "F" else 0),
            "transaction versus engine-call count")''', '''    logical = None
    if letter == "M1":
        logical = mixed_logical_counts(counts, operations)
    else:
        require(total == operations + (counts.get("UPDATE", 0) if letter == "F" else 0),
                "transaction versus engine-call count")''')
    text = replace_one(text, '"workload_calls": counts, "final_workload_histogram": heartbeat}',
        '"workload_calls": counts, "mixed_logical_counts": logical, "final_workload_histogram": heartbeat}')
    return replace_one(text, '''            require(not args.telemetry, "qualification cannot masquerade as full telemetry run")''',
        '''            require(args.letter == "M1" and qualification ==
                    (10000000, 20000000, "/dev/nvme2n1"), "explicit mixed qualification only")''')


def splinter_runner(text):
    text = replace_one(text, 'axiom-ycsb-postload-splinter-wal-off-a-5b-20260921-*.service',
        'axiom-ycsb-eval-splinter-mixed-*.service')
    text = replace_one(text, '[[ $campaign_root == "$result" && $workload == A ]]',
        '[[ $campaign_root == "$result" && $workload == M1 ]]')
    text = replace_one(text, '    *) fail workload ;;', '''    M1) operations=1000000000; distribution=zipfian; reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1 ;;
    *) fail workload ;;''')
    text = replace_one(text, """sha256sum -c qualification/fresh-results.sha256
python3 -c 'import json; r=json.load(open("qualification/fresh-result.json")); assert r["validation"] == "PASS" and r["wal_enabled"] is False'""",
        '''[[ $records == 5000000000 || $records == 10000000 ]] || fail unsupported-scale
if [[ $records == 5000000000 ]]; then
    sha256sum -c qualification/fresh-results.sha256
    python3 -c 'import json; r=json.load(open("qualification/fresh-result.json")); assert r["validation"] == "PASS" and r["wal_enabled"] is False and r["workload"] == "M1" and r["records"] == 10000000 and r["transactions"] == 20000000 and r["qualification_only"] is True'
fi''')
    text = replace_one(text, 'esac\n{', '''esac
qualification_args=()
if [[ $records == 10000000 ]]; then
    operations=20000000
    qualification_args=(--qualification-records 10000000 --qualification-operations 20000000 --qualification-database "$raw")
fi
{''')
    text = replace_one(text, "printf 'records=5000000000\\noperations=%s", "printf 'records=%s\\noperations=%s")
    text = replace_one(text, '"$operations" "$run_threads" "$workload"', '"$records" "$operations" "$run_threads" "$workload"')
    text = replace_one(text, '-p recordcount=5000000000', '-p "recordcount=$records"')
    text = replace_one(text, 'run.log --telemetry --wal-disabled',
        'run.log --telemetry --wal-disabled "${qualification_args[@]}"')
    return text


def rocks_runner(text, root):
    text = replace_one(text, 'study=/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2',
        'study=' + shlex.quote(str(root)))
    prefix = 'axiom-ycsb-range-e-waloff5b-'
    if text.count(prefix) != 3:
        raise RuntimeError('qualified Rocks service prefix changed')
    text = text.replace(prefix, 'axiom-ycsb-eval-rocks-mixed-')
    text = replace_one(text, '[[ $# == 5 ]]', '[[ $# == 6 ]]')
    text = replace_one(text, 'usage: --launch axiom|rocks A|B|C|D|E|F OPERATIONS PREDECESSOR_STATUS_OR_-',
        'usage: --launch rocks M1 OPERATIONS - RECORDS')
    text = replace_one(text, 'engine=$2; letter=$3; operations=$4; predecessor=$5',
        'engine=$2; letter=$3; operations=$4; predecessor=$5; records=$6')
    text = replace_one(text, '[[ $engine == rocks && $letter == A && $operations == 1000000000 ]]',
        '[[ $engine == rocks && $letter == M1 && '
        '( $records == 5000000000 && $operations == 1000000000 || '
        '$records == 10000000 && $operations == 20000000 ) ]]')
    text = replace_one(text, '[[ $letter =~ ^[A-F]$ &&', '[[ $letter == M1 &&')
    text = replace_one(text, '    [[ $engine == axiom || $engine == rocks ]] || fail engine',
        '''    if [[ $records == 5000000000 ]]; then
        (cd "$study" && sha256sum -c qualification/results.sha256)
        python3 -c 'import json,sys; r=json.load(open(sys.argv[1])); assert r["validation"] == "PASS" and r["engine"] == "rocks" and r["workload"] == "M1" and r["records"] == 10000000 and r["transactions"] == 20000000 and r["wal_enabled"] is False' "$study/qualification/summary.json"
    fi
    [[ $engine == rocks ]] || fail engine''')
    text = replace_one(text, '''printf 'engine=%s\\nworkload_letter=%s\\nrecords=5000000000\\noperations=%s\\npage_cache_bytes=65536\\nload_threads=16\\nrun_threads=96\\nphases=load run\\n' "$engine" "$letter" "$operations"''',
        '''printf 'engine=%s\\nworkload_letter=%s\\nrecords=%s\\noperations=%s\\npage_cache_bytes=65536\\nload_threads=16\\nrun_threads=96\\nphases=load run\\n' "$engine" "$letter" "$records" "$operations"''')
    text = replace_one(text, 'operations=$(field launch.env operations)',
        'operations=$(field launch.env operations); records=$(field launch.env records)')
    text = replace_one(text, '''printf 'runner_pid=%s\\nrunner_start_ticks=%s\\nengine=%s\\nworkload_letter=%s\\nrecords=5000000000\\noperations=%s\\n' "$$" "$(ticks "$$")" "$engine" "$letter" "$operations"''',
        '''printf 'runner_pid=%s\\nrunner_start_ticks=%s\\nengine=%s\\nworkload_letter=%s\\nrecords=%s\\noperations=%s\\n' "$$" "$(ticks "$$")" "$engine" "$letter" "$records" "$operations"''')
    text = replace_one(text, '    *) fail frozen-workload ;;',
        '    M1) p_read=0.5; p_update=0.2; p_insert=0.1; p_scan=0.1; p_rmw=0.1 ;;\n    *) fail frozen-workload ;;')
    text = replace_one(text, '-p recordcount=5000000000', '-p "recordcount=$records"')
    text = replace_one(text, '    ln -- "$study/bin/$engine-ycsb" "$result/ycsb"',
        '''    ln -- "$study/bin/$engine-ycsb" "$result/ycsb"
    cp -- "$study/progress.py" "$study/stop_tracked_ycsb_run.sh" "$result/"''')
    text = replace_one(text, 'sample_process_system_io.sh ycsb launch.env)',
        'sample_process_system_io.sh progress.py stop_tracked_ycsb_run.sh ycsb launch.env)')
    return replace_one(text, 'run.log --telemetry --wal-disabled',
        'run.log --records "$records" --telemetry --wal-disabled')
