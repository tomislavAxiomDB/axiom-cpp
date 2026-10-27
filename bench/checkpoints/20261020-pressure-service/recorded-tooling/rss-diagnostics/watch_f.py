#!/usr/bin/env python3
"""Read-only observation of the exact running F process; never changes or stops it."""
import datetime,json,pathlib,subprocess,time,hashlib
R=pathlib.Path(__file__).resolve().parent
root=R.parent
prep=json.loads((root/'preparation-waloff-f-v17.json').read_text())
packet=pathlib.Path(prep['kv']['result_dir'])
identity=json.loads((packet/'native-identity.json').read_text())
proc=pathlib.Path('/proc')/str(identity['native_pid'])
out=R/'f-v17-resident-categories.jsonl'
assert not out.exists()
state=dict(state='RUNNING',started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),identity=identity,
    method='Read-only /proc status polling at100ms; bounded PAGEMAP_SCAN with flags0 when high-water increases, at most once per second, plus10s periodic captures. Same native VMA classification. No ptrace, no engine configuration or binary changes.',
    sampler_sha256=hashlib.sha256((R/'sample_external').read_bytes()).hexdigest(),captures=0,failed_captures=0,capture_total_us=0)
(R/'f-v17-observer-status.json').write_text(json.dumps(state,indent=2)+'\n')
last_capture=0;last_hwm=0
with out.open('x') as log:
    while proc.exists():
        try:
            fields=(proc/'stat').read_text().rsplit(')',1)[1].split()
            if fields[19]!=identity['native_start_ticks']:break
            argv=(proc/'cmdline').read_bytes().split(b'\0')
            if not argv or argv[0]!=str(packet/'ycsb').encode():break
            if identity['unit'] not in (proc/'cgroup').read_text():raise RuntimeError('cgroup changed')
            status=dict(line.split(':',1) for line in (proc/'status').read_text().splitlines())
            rss=int(status['VmRSS'].split()[0]);hwm=int(status['VmHWM'].split()[0]);now=time.monotonic()
            if now-last_capture>=10 or (hwm>last_hwm and now-last_capture>=1):
                capture=subprocess.run([str(R/'sample_external'),str(identity['native_pid'])],text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
                row=json.loads(capture.stdout)
                row.update(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),pid=identity['native_pid'],vmrss_before_kib=rss,vmhwm_before_kib=hwm,trigger='new-high-water' if hwm>last_hwm else 'periodic',returncode=capture.returncode)
                log.write(json.dumps(row)+'\n');log.flush()
                state['captures']+=1;state['failed_captures']+=capture.returncode!=0;state['capture_total_us']+=row['capture_us']
                last_capture=now;last_hwm=hwm
                (R/'f-v17-latest-resident.json').write_text(json.dumps(row,indent=2)+'\n')
                (R/'f-v17-observer-status.json').write_text(json.dumps(state,indent=2)+'\n')
        except (FileNotFoundError,ProcessLookupError,KeyError):break
        time.sleep(.1)
state.update(state='EXITED',finished_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
(R/'f-v17-observer-status.json').write_text(json.dumps(state,indent=2)+'\n')
print(json.dumps(state),flush=True)
