#!/usr/bin/env python3
"""One bounded warmup capture of actual WAL job sizes and sync-worker stages."""
from pathlib import Path
import datetime, hashlib, json, subprocess, time

r=Path(__file__).resolve().parent
p=r/'relational-durable-v22'
status=p/'wal-size-timing-status.json'
state={'state':'PREPARING','question':'Are current WAL jobs mostly minimally padded pages, and is remaining sync-worker time spent preparing, waiting for writes/retirement, or syncing?',
       'decision':'If padding remains substantial, examine page closure frequency. If preparation or prepared-to-sync time dominates, attribute its actual dependency before changing code. Otherwise retain batching and assess full throughput; do not infer a bandwidth bottleneck from submission counts.',
       'limits':'Eight-second warmup probes perturb timing; current implementation only. Submitted bytes include padding and file headers. Padding/submitted ratio has bounded capture-edge mismatch. Sync-worker stages are matched per thread, not sums of caller latency.'}
def save():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 status.write_text(json.dumps(state,indent=2)+'\n')
def identity(pid):return int(Path('/proc',str(pid),'stat').read_text().rsplit(')',1)[1].split()[19])
save()
try:
 run=json.loads((p/'run-status.json').read_text());assert run['state']=='RUNNING'
 pid=run['native_pid'];ticks=run['native_start_ticks'];assert identity(pid)==ticks
 plan=json.loads((p/'plan.json').read_text());binary=plan['argv'][0]
 assert Path('/proc',str(pid),'exe').resolve()==Path(binary)
 assert hashlib.sha256(Path(binary).read_bytes()).hexdigest()==plan['binary_sha256']
 begin=next(json.loads(x) for x in (p/'diagnostic.jsonl').open() if json.loads(x).get('event')=='mixed-begin')
 assert time.monotonic_ns()<begin['warmup_end_monotonic_ns']-60*10**9,'outside safe warmup interval'
 layout=subprocess.check_output(['gdb','-batch','-ex','ptype /o axiom::WAL',binary],text=True)
 assert '/*    360      |       8 */    uint64_t stream_bytes_;' in layout
 (p/'wal-size-layout.txt').write_text(layout)
 prep='_ZN5axiom8Database14PrepareWalSyncERiRmRPNS_16WalWritePipelineES2_RNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE'
 sync='_ZN5axiom7storage12_GLOBAL__N_16Volume4SyncEb'
 retire='_ZN5axiom8Database14WaitWalRetiredERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE'
 write='_ZN5axiom7storage6pwriteEiPKvml'
 pad='0x1931b0' # verified part.0 entry in this exact hashed binary
 program=f'''
uprobe:{binary}:{write} /pid=={pid} && comm=="axiom-walwrite"/ {{ @write_start[tid]=nsecs; @write_bytes=stats(arg2); @write_sizes[arg2]=count(); }}
uretprobe:{binary}:{write} /pid=={pid} && @write_start[tid]/ {{ @write_us=stats((nsecs-@write_start[tid])/1000); if ((int64)retval<0) {{ @write_errors=count(); }} delete(@write_start[tid]); }}
uprobe:{binary}:{pad} /pid=={pid}/ {{ $stream=*(uint64*)uptr(arg0+360); $padding=(4096-($stream%4096))%4096; @padding_bytes[comm]=stats($padding); @padding_hist[comm]=hist($padding); }}
uprobe:{binary}:{prep} /pid=={pid}/ {{ $now=nsecs; @prep[tid]=$now; if (comm=="axiom-walsync" && @sync_end[tid]) {{ @sync_return_to_next_prepare_us=stats(($now-@sync_end[tid])/1000); delete(@sync_end[tid]); }} }}
uretprobe:{binary}:{prep} /pid=={pid} && @prep[tid]/ {{ $now=nsecs; @prepare_us[comm]=stats(($now-@prep[tid])/1000); if (comm=="axiom-walsync") {{ @prepared[tid]=$now; }} delete(@prep[tid]); }}
uprobe:{binary}:{retire} /pid=={pid} && comm=="axiom-walsync"/ {{ @retire[tid]=nsecs; }}
uretprobe:{binary}:{retire} /pid=={pid} && @retire[tid]/ {{ @retire_us=stats((nsecs-@retire[tid])/1000); delete(@retire[tid]); }}
uprobe:{binary}:{sync} /pid=={pid} && comm=="axiom-walsync"/ {{ $now=nsecs; @sync_start[tid]=$now; if (@prepared[tid]) {{ @prepared_to_sync_us=stats(($now-@prepared[tid])/1000); delete(@prepared[tid]); }} }}
uretprobe:{binary}:{sync} /pid=={pid} && @sync_start[tid]/ {{ $now=nsecs; @sync_us=stats(($now-@sync_start[tid])/1000); @sync_end[tid]=$now; delete(@sync_start[tid]); }}
interval:s:8 {{ exit(); }}
END {{ clear(@write_start); clear(@prep); clear(@prepared); clear(@retire); clear(@sync_start); clear(@sync_end); }}
'''
 (p/'wal-size-timing.bt').write_text(program)
 state.update(state='CAPTURING',native_pid=pid,native_start_ticks=ticks,binary_sha256=plan['binary_sha256'],begin_monotonic_ns=time.monotonic_ns(),warmup_end_monotonic_ns=begin['warmup_end_monotonic_ns'])
 save()
 with (p/'wal-size-timing.log').open('w') as log:
  result=subprocess.run(['sudo','-n','timeout','-k','2','20','bpftrace',str(p/'wal-size-timing.bt')],stdout=log,stderr=subprocess.STDOUT,timeout=30)
 state.update(returncode=result.returncode,end_monotonic_ns=time.monotonic_ns())
 assert result.returncode==0,'capture failed'
 assert state['end_monotonic_ns']<begin['warmup_end_monotonic_ns'],'capture crossed scored boundary'
 output=(p/'wal-size-timing.log').read_text()
 for required in ['@write_bytes:', '@padding_bytes[', '@prepare_us[axiom-walsync]', '@prepared_to_sync_us:', '@sync_us:']:
  assert required in output,required
 assert 'Lost ' not in output and 'lost events' not in output,'probe reported losses'
 assert identity(pid)==ticks
 state['state']='CAPTURED_REVIEW_REQUIRED'
except BaseException as error:
 state.update(state='FAILED',error=repr(error));raise
finally:save()
