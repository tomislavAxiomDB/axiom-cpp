#!/usr/bin/python3
"""Bounded, PID-identity guarded kernel profiling. All output stays alongside this v32 tooling.
No trace event stream is exported. Maps have counted update/stack failures.
Device means block requests (not application writes); bio/request merges separate.
Scheduler sums are clipped to observed intervals; final open intervals are included.
"""
import argparse, collections, ctypes, datetime, hashlib, json, os, pathlib, signal, subprocess, sys, time
from bcc import BPF
ROOT=pathlib.Path(__file__).resolve().parent
p=argparse.ArgumentParser()
p.add_argument('--pid',type=int,required=True);p.add_argument('--start-ticks',required=True)
p.add_argument('--seconds',type=float,default=10);p.add_argument('--label',required=True)
p.add_argument('--mode',choices=['scheduler','device','both'],default='both')
p.add_argument('--stack-every',type=int,default=128);p.add_argument('--mechanics-only',action='store_true')
p.add_argument('--expected-binary', required=True);p.add_argument('--expected-sha256', required=True)
a=p.parse_args()
EXPECTED=pathlib.Path(a.expected_binary).resolve()
assert hashlib.sha256(EXPECTED.read_bytes()).hexdigest()==a.expected_sha256
EXPECTED_STAT=EXPECTED.stat()
EXPECTED_ID=(EXPECTED_STAT.st_dev,EXPECTED_STAT.st_ino,EXPECTED_STAT.st_size,EXPECTED_STAT.st_mtime_ns,EXPECTED_STAT.st_ctime_ns)
assert 0 < a.seconds <= 20 and a.stack_every>0
assert a.label.replace('-','').replace('_','').isalnum()
OUT=ROOT/a.label;OUT.mkdir(exist_ok=False)
def save(n,x): (OUT/n).write_text(json.dumps(x,indent=2)+'\n')
def ident():
 s=pathlib.Path(f'/proc/{a.pid}/stat').read_text().rsplit(')',1)[1].split()
 assert s[19]==str(a.start_ticks) and s[0] not in ('X','Z'),s
 exe=os.readlink(f'/proc/{a.pid}/exe');assert exe==str(EXPECTED),exe
 current=pathlib.Path(f'/proc/{a.pid}/exe').stat();assert (current.st_dev,current.st_ino,current.st_size,current.st_mtime_ns,current.st_ctime_ns)==EXPECTED_ID
 return dict(pid=a.pid,start_ticks=s[19],exe=exe,binary_sha256=a.expected_sha256)
def proc_threads():
 d={}
 for t in pathlib.Path(f'/proc/{a.pid}/task').iterdir():
  try:d[t.name]={k:(t/k).read_text() for k in ('comm','stat','schedstat','wchan')}
  except OSError:pass
 return d
id0=ident()
assert hashlib.sha256(pathlib.Path(f'/proc/{a.pid}/exe').read_bytes()).hexdigest()==a.expected_sha256
assert pathlib.Path('/sys/class/nvme/nvme2/serial').read_text().strip()=='AWS648C7147E0B6DA632'
assert pathlib.Path('/sys/class/block/nvme2n1/dev').read_text().strip()=='259:5'
if not a.mechanics_only: assert id0['exe'].endswith('/ycsb'),id0
assert a.expected_sha256=='bb982ba6a6c0c3dccf6de3502bc827d409fffbc5e05ed7eaf2b2cb904d7a24fd','journal callsite is verified only for the frozen v32 binary'
maps_text=pathlib.Path(f'/proc/{a.pid}/maps').read_text()
base_rows=[line.split() for line in maps_text.splitlines() if line.endswith(str(EXPECTED)) and int(line.split()[2],16)==0]
assert len(base_rows)==1
binary_base=int(base_rows[0][0].split('-')[0],16)
# Frozen disassembly: AppendProducerRecordsAvailable+0x87b calls storage::pwrite;
# its return address is0x351900 (+0x880). Only that scratch-write call is counted.
journal_return_address=binary_base+0x351900
code=r'''
#include <uapi/linux/ptrace.h>
#include <linux/sched.h>
#include <linux/blk-mq.h>
#define TARGET_PID PID_VALUE
#define TARGET_DEV ((259U<<20)|5U)
#define STACK_EVERY STACK_EVERY_VALUE
#define JOURNAL_RETURN JOURNAL_RETURN_VALUE
BPF_ARRAY(enabled, u64, 1);
BPF_PERCPU_ARRAY(diag, u64, 24);
static __always_inline void diagnostic(u32 n) { u64 *v=diag.lookup(&n);if(v)(*v)++; }
static __always_inline int live() {u32 z=0;u64 *v=enabled.lookup(&z);return v&&*v;}
struct timing {u64 running,blocked,runnable,unknown;u64 switches,wakes,sampled;char comm[TASK_COMM_LEN];};
struct pending {u64 since,ready;u32 state;int kstack,ustack;u32 sampled;char comm[TASK_COMM_LEN];};
BPF_HASH(thread_times,u32,struct timing,4096);
BPF_HASH(off,u32,struct pending,4096);
BPF_HASH(on,u32,u64,4096);
struct skey {u32 tid;int kstack,ustack;char comm[TASK_COMM_LEN];};
struct sval {u64 count,blocked,runnable,unknown;};
BPF_HASH(stacks,struct skey,struct sval,16384);
BPF_STACK_TRACE(stack_traces,16384);
struct hkey {u32 kind;u32 slot;};
BPF_PERCPU_HASH(sched_hist,struct hkey,u64,128);
static __always_inline struct timing *thread(u32 t, struct task_struct *task) {
 struct timing zero={};struct timing *v=thread_times.lookup_or_try_init(&t,&zero);
 if(v) bpf_probe_read_kernel(v->comm,sizeof(v->comm),task->comm);else diagnostic(0);
 return v;
}
int sched_switch(struct bpf_raw_tracepoint_args *ctx) {
 if(!live())return 0;
 struct task_struct *prev=(void *)ctx->args[1],*next=(void *)ctx->args[2];
 u32 pg=0,ng=0,pt=0,nt=0,state=ctx->args[3];u64 now=bpf_ktime_get_ns();
 bpf_probe_read_kernel(&pg,sizeof(pg),&prev->tgid);bpf_probe_read_kernel(&ng,sizeof(ng),&next->tgid);
 if(pg==TARGET_PID) {
  bpf_probe_read_kernel(&pt,sizeof(pt),&prev->pid);struct timing *v=thread(pt,prev);
  if(v){u64 *start=on.lookup(&pt);if(start&&now>=*start)v->running+=now-*start;on.delete(&pt);v->switches++;}
  if (!(state & TASK_DEAD)) {
  struct pending item={.since=now,.ready=(ctx->args[0]||state==0)?now:0,.state=state,.kstack=-1,.ustack=-1};
  bpf_probe_read_kernel(&item.comm,sizeof(item.comm),prev->comm);
  if(!item.ready&&((bpf_get_prandom_u32()%STACK_EVERY)==0)) {
   item.sampled=1;item.kstack=stack_traces.get_stackid(ctx,0);item.ustack=stack_traces.get_stackid(ctx,BPF_F_USER_STACK);
   if(item.kstack<0)diagnostic(2);if(item.ustack<0)diagnostic(3);if(v)v->sampled++;
  }
  if(off.update(&pt,&item))diagnostic(1);
  } else { off.delete(&pt); diagnostic(7); }
 }
 if(ng==TARGET_PID) {
  bpf_probe_read_kernel(&nt,sizeof(nt),&next->pid);struct timing *v=thread(nt,next);
  struct pending *s=off.lookup(&nt);
  if(s) {
   u64 blocked=0,runnable=0,unknown=0;
   if(s->ready){blocked=s->ready-s->since;runnable=now-s->ready;}else unknown=now-s->since;
   if(v){v->blocked+=blocked;v->runnable+=runnable;v->unknown+=unknown;}
   if(runnable){struct hkey hk={.kind=0,.slot=bpf_log2l(runnable/1000)};u64 z=0;u64 *h=sched_hist.lookup_or_try_init(&hk,&z);if(h)(*h)++;else diagnostic(5);}
   if(s->sampled){struct skey key={.tid=nt,.kstack=s->kstack,.ustack=s->ustack};__builtin_memcpy(key.comm,s->comm,sizeof(key.comm));struct sval z={};struct sval *sv=stacks.lookup_or_try_init(&key,&z);if(sv){sv->count++;sv->blocked+=blocked;sv->runnable+=runnable;sv->unknown+=unknown;}else diagnostic(4);}
   off.delete(&nt);
  }
  if(on.update(&nt,&now))diagnostic(6);
 }
 return 0;
}
int sched_wakeup(struct bpf_raw_tracepoint_args *ctx) {
 if(!live())return 0;struct task_struct *task=(void *)ctx->args[0];u32 t=0,g=0;
 bpf_probe_read_kernel(&g,sizeof(g),&task->tgid);if(g!=TARGET_PID)return 0;
 bpf_probe_read_kernel(&t,sizeof(t),&task->pid);struct pending *s=off.lookup(&t);
 if(s&&!s->ready)s->ready=bpf_ktime_get_ns();struct timing *v=thread(t,task);if(v)v->wakes++;return 0;
}
struct request_state {u64 issued;u64 bytes;u64 remain;u32 op;u32 issuer_pid;char comm[TASK_COMM_LEN];};
struct io_key {u32 op;u32 issuer_pid;char comm[TASK_COMM_LEN];};
struct io_value {u64 issued,complete,bytes,service_ns,max_ns,errors;};
BPF_HASH(requests,u64,struct request_state,32768);
BPF_PERCPU_HASH(io_totals,struct io_key,struct io_value,4096);
BPF_PERCPU_HASH(io_hist,struct hkey,u64,256);
BPF_PERCPU_HASH(size_counts,u64,u64,1024);
BPF_ARRAY(depth,s64,1);
BPF_PERCPU_ARRAY(block_events,u64,12);
static __always_inline void bevent(u32 n){u64 *v=block_events.lookup(&n);if(v)(*v)++;}
static __always_inline int target_rq(struct request *rq){struct block_device *part=0;dev_t d=0;bpf_probe_read_kernel(&part,sizeof(part),&rq->part);if(part)bpf_probe_read_kernel(&d,sizeof(d),&part->bd_dev);return d==TARGET_DEV;}
static __always_inline int target_bio(struct bio *bio){struct block_device *part=0;dev_t d=0;bpf_probe_read_kernel(&part,sizeof(part),&bio->bi_bdev);if(part)bpf_probe_read_kernel(&d,sizeof(d),&part->bd_dev);return d==TARGET_DEV;}
static __always_inline void depth_delta(s64 delta){u32 z=0;s64 *v=depth.lookup(&z);if(v)__sync_fetch_and_add(v,delta);}
int rq_issue(struct bpf_raw_tracepoint_args *ctx){
 if(!live())return 0;struct request *rq=(void *)ctx->args[0];if(!target_rq(rq))return 0;
 u64 k=(u64)rq;u32 flags=0,bytes=0;bpf_probe_read_kernel(&flags,sizeof(flags),&rq->cmd_flags);bpf_probe_read_kernel(&bytes,sizeof(bytes),&rq->__data_len);
 struct request_state rs={.issued=bpf_ktime_get_ns(),.bytes=bytes,.remain=bytes,.op=flags&255,.issuer_pid=bpf_get_current_pid_tgid()>>32};bpf_get_current_comm(rs.comm,sizeof(rs.comm));
 struct request_state *old=requests.lookup(&k);if(old){bevent(2);}else depth_delta(1);
 if(requests.update(&k,&rs)){diagnostic(8);if(!old)depth_delta(-1);return 0;}
 struct io_key key={.op=rs.op,.issuer_pid=rs.issuer_pid};__builtin_memcpy(key.comm,rs.comm,sizeof(key.comm));struct io_value zero={};struct io_value *v=io_totals.lookup_or_try_init(&key,&zero);if(v)v->issued++;else diagnostic(9);bevent(0);return 0;
}
int rq_complete(struct bpf_raw_tracepoint_args *ctx){
 if(!live())return 0;struct request *rq=(void *)ctx->args[0];if(!target_rq(rq))return 0;
 u64 k=(u64)rq;struct request_state *s=requests.lookup(&k);if(!s){bevent(3);return 0;}
 u32 err=ctx->args[1],bytes=ctx->args[2];if(!err&&bytes<s->remain){s->remain-=bytes;bevent(4);return 0;}
 u64 dt=bpf_ktime_get_ns()-s->issued;struct io_key key={.op=s->op,.issuer_pid=s->issuer_pid};__builtin_memcpy(key.comm,s->comm,sizeof(key.comm));struct io_value zero={};struct io_value *v=io_totals.lookup_or_try_init(&key,&zero);if(v){v->complete++;v->bytes+=s->bytes;v->service_ns+=dt;if(dt>v->max_ns)v->max_ns=dt;if(err)v->errors++;}else diagnostic(10);
 struct hkey hk={.kind=s->op,.slot=bpf_log2l(dt/1000)};u64 z=0;u64 *h=io_hist.lookup_or_try_init(&hk,&z);if(h)(*h)++;else diagnostic(11);
 u64 sz=((u64)s->op<<56)|s->bytes;u64 *szv=size_counts.lookup_or_try_init(&sz,&z);if(szv)(*szv)++;else diagnostic(12);
 requests.delete(&k);depth_delta(-1);bevent(1);return 0;
}
int rq_requeue(struct bpf_raw_tracepoint_args *ctx){if(!live())return 0;struct request *rq=(void *)ctx->args[0];if(!target_rq(rq))return 0;u64 k=(u64)rq;struct request_state *s=requests.lookup(&k);if(s){requests.delete(&k);depth_delta(-1);}bevent(5);return 0;}
int rq_merge(struct bpf_raw_tracepoint_args *ctx){if(live()&&target_rq((void *)ctx->args[0]))bevent(6);return 0;}
int bio_backmerge(struct bpf_raw_tracepoint_args *ctx){if(live()&&target_bio((void *)ctx->args[0]))bevent(7);return 0;}
int bio_frontmerge(struct bpf_raw_tracepoint_args *ctx){if(live()&&target_bio((void *)ctx->args[0]))bevent(8);return 0;}
int bio_queue(struct bpf_raw_tracepoint_args *ctx){if(live()&&target_bio((void *)ctx->args[0]))bevent(9);return 0;}
int trace_bio_split(struct bpf_raw_tracepoint_args *ctx){if(live()&&target_bio((void *)ctx->args[0]))bevent(10);return 0;}
struct journal_pending_value {u64 started,requested;};
struct journal_total_value {u64 issued,completed,requested,bytes,elapsed_ns,errors,short_returns;};
BPF_HASH(journal_pending,u32,struct journal_pending_value,256);
BPF_PERCPU_HASH(journal_totals,u32,struct journal_total_value,256);
int journal_write_entry(struct pt_regs *ctx) {
 if(!live())return 0;u64 id=bpf_get_current_pid_tgid();if((id>>32)!=TARGET_PID)return 0;
 u64 return_address=0;if(bpf_probe_read_user(&return_address,sizeof(return_address),(void *)PT_REGS_SP(ctx))){diagnostic(13);return 0;}
 if(return_address!=JOURNAL_RETURN)return 0;
 u32 tid=id;struct journal_pending_value item={.started=bpf_ktime_get_ns(),.requested=PT_REGS_PARM3(ctx)};
 if(journal_pending.lookup(&tid))diagnostic(14);
 if(journal_pending.update(&tid,&item)){diagnostic(15);return 0;}
 struct journal_total_value zero={};struct journal_total_value *v=journal_totals.lookup_or_try_init(&tid,&zero);
 if(v){v->issued++;v->requested+=item.requested;}else diagnostic(16);return 0;
}
int journal_write_return(struct pt_regs *ctx) {
 if(!live())return 0;u32 tid=bpf_get_current_pid_tgid();struct journal_pending_value *item=journal_pending.lookup(&tid);if(!item)return 0;
 s64 result=PT_REGS_RC(ctx);u64 elapsed=bpf_ktime_get_ns()-item->started;
 struct journal_total_value zero={};struct journal_total_value *v=journal_totals.lookup_or_try_init(&tid,&zero);
 if(v){v->completed++;v->elapsed_ns+=elapsed;if(result>0)v->bytes+=result;if(result<0)v->errors++;else if(result<item->requested)v->short_returns++;}else diagnostic(17);
 journal_pending.delete(&tid);return 0;
}
'''.replace('PID_VALUE',str(a.pid)).replace('STACK_EVERY_VALUE',str(a.stack_every)).replace('JOURNAL_RETURN_VALUE',hex(journal_return_address)+'ULL')
(OUT/'program.c').write_text(code)
metadata=dict(identity=id0,mode=a.mode,seconds_requested=a.seconds,stack_sample_one_in=a.stack_every,started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),device='nvme2n1',device_dev='259:5',device_serial='AWS648C7147E0B6DA632',mechanics_only=a.mechanics_only)
metadata['journal_probe']=dict(symbol='_ZN5axiom7storage6pwriteEiPKvml',caller_return_elf='0x351900',caller_return_runtime=hex(journal_return_address),entry_and_return=True,note='Two PID-specific pwrite uprobes in this same bounded window; aggregates only the verified journal write caller. Overhead is additional to the original v31 kernel-only window.')
save('metadata.json',metadata);save('threads-before.json',proc_threads())
(OUT/'maps').write_text(pathlib.Path(f'/proc/{a.pid}/maps').read_text())
tc=time.monotonic();b=BPF(text=code,cflags=["-fms-extensions"]);metadata['compile_seconds']=time.monotonic()-tc
probes=[]
if a.mode in ('scheduler','both'): probes += [('sched_switch','sched_switch'),('sched_wakeup','sched_wakeup'),('sched_wakeup_new','sched_wakeup')]
if a.mode in ('device','both'):probes += [(x,x.replace('block_','')) for x in ('block_rq_issue','block_rq_complete','block_rq_requeue','block_rq_merge','block_bio_backmerge','block_bio_frontmerge','block_bio_queue','block_split')];probes[-1]=('block_split','trace_bio_split')
for tp,fn in probes:b.attach_raw_tracepoint(tp=tp,fn_name=fn)
b.attach_uprobe(name=str(EXPECTED),sym='_ZN5axiom7storage6pwriteEiPKvml',fn_name='journal_write_entry',pid=a.pid)
b.attach_uretprobe(name=str(EXPECTED),sym='_ZN5axiom7storage6pwriteEiPKvml',fn_name='journal_write_return',pid=a.pid)
ident();zero=ctypes.c_int(0);start=time.monotonic_ns();b['enabled'][zero]=ctypes.c_ulonglong(1)
metadata['capture_started_monotonic_ns']=start;save('metadata.json',metadata)
depth_samples=[];aborted=None
try:
 deadline=time.monotonic()+a.seconds
 while time.monotonic()<deadline:
  ident()
  if a.mode in ('device','both'):depth_samples.append((time.monotonic_ns(),b['depth'][zero].value))
  time.sleep(.01 if a.mode in ('device','both') else .1)
except BaseException as ex:aborted=repr(ex)
finally:
 b['enabled'][zero]=ctypes.c_ulonglong(0);end=time.monotonic_ns();time.sleep(.05)
metadata.update(capture_finished_monotonic_ns=end,capture_seconds=(end-start)/1e9,aborted=aborted,probes=probes)
try:metadata['identity_after']=ident();save('threads-after.json',proc_threads())
except Exception as ex:metadata['identity_after_error']=repr(ex)
def percpu_sum(v):return sum(x if isinstance(x,int) else x.value for x in v)
diag={str(k.value):percpu_sum(v) for k,v in b['diag'].items()}
metadata['diagnostics']=diag
metadata['diagnostic_labels']={0:'thread_map_update_failure',1:'off_map_update_failure',2:'kernel_stack_error',3:'user_stack_error',4:'stack_aggregate_map_failure',5:'sched_hist_map_failure',6:'on_map_update_failure',7:'thread_exit_switches_excluded_from_tails',8:'request_map_update_failure',9:'io_issue_aggregate_failure',10:'io_complete_aggregate_failure',11:'io_hist_map_failure',12:'size_map_failure'}
metadata['diagnostic_labels'].update({13:'journal_return_address_read_failure',14:'journal_nested_or_unreturned_write',15:'journal_pending_map_failure',16:'journal_entry_aggregate_failure',17:'journal_return_aggregate_failure'})
journal_rows=[]
for k,values in b['journal_totals'].items():
 row=dict(tid=k.value)
 for field in ('issued','completed','requested','bytes','elapsed_ns','errors','short_returns'):row[field]=sum(getattr(value,field) for value in values)
 journal_rows.append(row)
save('journal-writes.json',dict(rows=journal_rows,open_calls=[dict(tid=k.value,requested=v.requested,elapsed_ns_to_end=max(0,end-v.started)) for k,v in b['journal_pending'].items()],notes=['Application scratch-write calls from the verified AppendProducerRecordsAvailable callsite, not device request counts.','Successful bytes may comprise aligned retries/partial writes; errors and short returns remain separate. Initial already-running calls are excluded; end-open calls are preserved.','Call latency includes pressure admission, wrapper work and I/O. No extra capture window or per-event stream.']))
threads={int(k.value):{f:getattr(v,f) for f in ('running','blocked','runnable','unknown','switches','wakes','sampled')}|{'comm':v.comm.decode(errors='replace')} for k,v in b['thread_times'].items()}
pending_rows=[]
for k,v in b['off'].items():
 pending_rows.append(dict(tid=k.value,since=v.since,ready=v.ready,state=v.state))
 row=threads.get(k.value)
 if row is not None:
  if v.ready:row['blocked']+=max(0,v.ready-v.since);row['runnable']+=max(0,end-v.ready)
  else:row['blocked']+=max(0,end-v.since)
for k,v in b['on'].items():
 row=threads.get(k.value)
 if row is not None:row['running']+=max(0,end-v.value)
stackrows=[]
for k,v in b['stacks'].items():
 row={'tid':k.tid,'comm':k.comm.decode(errors='replace'),'kernel_stack_id':k.kstack,'user_stack_id':k.ustack,**{f:getattr(v,f) for f in ('count','blocked','runnable','unknown')}}
 for kind,sid in [('kernel',k.kstack),('user',k.ustack)]:
  try: addrs=list(b['stack_traces'].walk(sid)) if sid>=0 else []
  except Exception:addrs=[]
  row[kind+'_addresses']=[hex(x) for x in addrs]
  row[kind+'_symbols']=[b.ksym(x).decode(errors='replace') if kind=='kernel' else b.sym(x,a.pid,show_module=True,show_offset=True).decode(errors='replace') for x in addrs]
 stackrows.append(row)
save('scheduler.json',dict(threads=threads,pending_intervals=pending_rows,stacks=sorted(stackrows,key=lambda x:x['blocked']+x['unknown'],reverse=True),runnable_us_log2_hist=[dict(kind=k.kind,slot=k.slot,count=percpu_sum(v)) for k,v in b['sched_hist'].items()],notes=['Times are nanoseconds, summed across threads, not wall time.','Initial interval before first switch is absent; final pending sleeping/runnable interval included; TASK_DEAD switches excluded. Unknown means a completed off-CPU interval without observed wakeup. Final still-sleeping intervals count as blocked.','Stack durations are sampled at one in N blocked switches; do not interpret as exhaustive wait attribution.','Stacks collected at switch-out before the thread sleeps. Negative stack IDs and map errors are preserved.']))
io=[]
for k,vs in b['io_totals'].items():
 row=dict(op=k.op,issuer_pid=k.issuer_pid,comm=k.comm.decode(errors='replace'))
 for f in ('issued','complete','bytes','service_ns','errors'):row[f]=sum(getattr(v,f) for v in vs)
 row['max_ns']=max(getattr(v,'max_ns') for v in vs);io.append(row)
open_requests=[dict(address=hex(k.value),op=v.op,bytes=v.bytes,remain=v.remain,service_ns_to_end=max(0,end-v.issued),comm=v.comm.decode(errors='replace')) for k,v in b['requests'].items()]
events={str(k.value):percpu_sum(v) for k,v in b['block_events'].items()}
save('device.json',dict(io=io,open_requests=open_requests,depth_samples=depth_samples,depth_at_end=b['depth'][zero].value,events=events,event_labels={0:'issued',1:'completed',2:'reissued_without_requeue',3:'unmatched_complete_including_initial_requests',4:'partial_complete',5:'requeue',6:'request_merge',7:'bio_backmerge',8:'bio_frontmerge',9:'bio_queue',10:'bio_split'},latency_us_log2_hist=[dict(op=k.kind,slot=k.slot,count=percpu_sum(v)) for k,v in b['io_hist'].items()],sizes=[dict(op=k.value>>56,bytes=k.value&((1<<56)-1),count=percpu_sum(v)) for k,v in b['size_counts'].items()],notes=['Request issue->final completion timing measures block-layer dispatch residence, not application or admission time.','Requests already issued at capture start are unmatched and omitted from depth; first sampling transient is explicitly retained.','Average concurrency may be calculated from summed service time plus open-request clipped residence divided by capture time if requeue/reissue and map errors are zero.','Depth uses atomic updates and 100 Hz samples; samples can miss short extremes.','No per-event userspace stream; map and stack errors counted.','Request merge, bio merge and split event counts are separate. Issuing comm may be kernel worker, not original application caller.']))
save('metadata.json',metadata)
b.cleanup()
for path in OUT.iterdir():os.chown(path,1000,1000)
os.chown(OUT,1000,1000)
print(json.dumps(dict(output=str(OUT),capture_seconds=metadata['capture_seconds'],aborted=aborted,diagnostics=diag)))
if aborted:sys.exit(2)
