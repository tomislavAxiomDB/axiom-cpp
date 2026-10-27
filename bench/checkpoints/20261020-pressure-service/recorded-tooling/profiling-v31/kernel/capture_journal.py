#!/usr/bin/python3
import argparse,ctypes,datetime,hashlib,json,os,pathlib,subprocess,time
from bcc import BPF
R=pathlib.Path('/mnt/nvme1/axiom-pressure-service.20261020/profiling-v31');BIN='/mnt/ebs-archive/axiom-partition-result-alignment-v29-bin/ycsb'
p=argparse.ArgumentParser();p.add_argument('--pid',type=int,required=True);p.add_argument('--start-ticks',required=True);p.add_argument('--label',required=True);p.add_argument('--seconds',type=int,default=8);a=p.parse_args();assert 0<a.seconds<=15 and a.label.replace('-','').isalnum()
P=R/a.label;P.mkdir(exist_ok=False)
def save(n,x):(P/n).write_text(json.dumps(x,indent=2)+'\n')
def identity():
 t=pathlib.Path(f'/proc/{a.pid}/stat').read_text().rsplit(')',1)[1].split();assert t[19]==a.start_ticks and t[0] not in 'ZX';assert os.readlink(f'/proc/{a.pid}/exe')==BIN
identity();assert hashlib.sha256(pathlib.Path(BIN).read_bytes()).hexdigest()=='95fd20d68cd57bcecc39709466242be078773d4236cd8e131588f86a9395e9ae'
# Offsets come from DWARF for this exact binary; independently rechecked now without attaching GDB.
fields={'mask_bytes_':32,'producers_':64,'header_bytes_':72,'fill_':112,'sealed_records_':144,'consumed_':160,'batch_read_records_':200}
exprs=[]
for f in fields:exprs+=['-ex',f'p (unsigned long)&((\'axiom::detail::StreamingRouteJournal\'*)0)->{f}']
g=subprocess.run(['gdb','-q','-batch',BIN,*exprs],capture_output=True,text=True,check=True);(P/'verified-dwarf-offsets.txt').write_text(g.stdout+g.stderr)
import re
values=[int(x) for x in re.findall(r'= (\d+)',g.stdout)];assert values==list(fields.values()),(values,fields)
code=r'''
#include <uapi/linux/ptrace.h>
BPF_ARRAY(enabled,u64,1);BPF_PERCPU_ARRAY(diag,u64,8);
struct key {u64 object;u64 block_records;u64 unread_blocks;u32 busy;u32 mask;u32 producers;};
struct state {u64 begin;struct key key;};
struct value {u64 count,ns,maximum;u64 min_unread,max_unread;};
BPF_HASH(pending,u32,struct state,1024);
BPF_PERCPU_HASH(totals,struct key,struct value,32768);
static __always_inline void count(u32 n){u64 *v=diag.lookup(&n);if(v)(*v)++;}
static __always_inline int live(){u32 z=0;u64 *v=enabled.lookup(&z);return v&&*v;}
int enter(struct pt_regs *ctx){
 if(!live())return 0;u64 id=bpf_get_current_pid_tgid();if((id>>32)!=PID_VALUE)return 0;u32 tid=id;u64 obj=PT_REGS_PARM1(ctx);
 u64 mask=0,producers=0,header=0,fill=0,sealed=0,consumed=0,busy=0;
 if(bpf_probe_read_user(&mask,8,(void *)(obj+32))||bpf_probe_read_user(&producers,8,(void *)(obj+64))||bpf_probe_read_user(&header,8,(void *)(obj+72))||bpf_probe_read_user(&fill,8,(void *)(obj+112))||bpf_probe_read_user(&consumed,8,(void *)(obj+160))||bpf_probe_read_user(&sealed,8,(void *)(obj+144))||bpf_probe_read_user(&busy,8,(void *)(obj+200))){count(2);return 0;}
 if(mask>32||header>=65536||sealed<consumed){count(3);return 0;}
 if(!fill){count(4);return 0;}
 u64 block=(65536-header)/(8+mask);if(!block){count(3);return 0;}
 struct state s={.begin=bpf_ktime_get_ns(),.key={.object=obj,.block_records=block,.unread_blocks=(sealed-consumed)/block,.busy=busy!=0,.mask=mask,.producers=producers}};
 if(pending.update(&tid,&s))count(5);count(0);return 0;
}
int leave(struct pt_regs *ctx){
 if(!live())return 0;u64 id=bpf_get_current_pid_tgid();if((id>>32)!=PID_VALUE)return 0;u32 tid=id;struct state *s=pending.lookup(&tid);if(!s){count(6);return 0;}
 u64 ns=bpf_ktime_get_ns()-s->begin;struct value zero={};struct value *v=totals.lookup_or_try_init(&s->key,&zero);if(v){v->count++;v->ns+=ns;if(ns>v->maximum)v->maximum=ns;}else count(7);pending.delete(&tid);count(1);return 0;
}
'''.replace('PID_VALUE',str(a.pid))
(P/'program.c').write_text(code)
m=dict(pid=a.pid,start_ticks=a.start_ticks,binary=BIN,offsets=fields,started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),notes=['Counts/timings are instrumented Seal invocations, not clean workload latency.','Unread counter snapshot loads consumed before sealed; consumer busy state is an observational snapshot, not a new synchronization guarantee.','unread_blocks=floor((sealed-consumed)/block_records) at Seal entry.','Successful return precedes writing result; incomplete entries and probe failures reported.'])
b=BPF(text=code);sym='_ZN5axiom6detail21StreamingRouteJournal4SealEv';b.attach_uprobe(name=BIN,sym=sym,fn_name='enter',pid=a.pid);b.attach_uretprobe(name=BIN,sym=sym,fn_name='leave',pid=a.pid);identity();z=ctypes.c_int(0);start=time.monotonic_ns();b['enabled'][z]=ctypes.c_ulonglong(1)
while time.monotonic_ns()-start<a.seconds*1e9:identity();time.sleep(.1)
b['enabled'][z]=ctypes.c_ulonglong(0);end=time.monotonic_ns();time.sleep(.05);identity()
rows=[]
for k,vs in b['totals'].items():rows.append(dict(object=hex(k.object),block_records=k.block_records,unread_blocks=k.unread_blocks,consumer_busy=k.busy,mask_bytes=k.mask,producers=k.producers,count=sum(v.count for v in vs),ns=sum(v.ns for v in vs),max_ns=max(v.maximum for v in vs)))
m.update(start_monotonic_ns=start,end_monotonic_ns=end,seconds=(end-start)/1e9,diagnostics={str(k.value):sum(v) for k,v in b['diag'].items()},incomplete_entries=len(b['pending']),diagnostic_labels={0:'entry',1:'return',2:'user_read_failure',3:'invalid_snapshot',4:'empty_seal',5:'pending_map_failure',6:'unmatched_return_including_boundary_or_empty',7:'aggregate_map_failure'})
save('metadata.json',m);save('seal-snapshots.json',rows);b.cleanup()
for f in P.iterdir():os.chown(f,1000,1000)
os.chown(P,1000,1000)
print(json.dumps(m))
