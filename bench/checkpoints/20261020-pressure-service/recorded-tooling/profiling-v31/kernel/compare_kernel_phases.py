#!/usr/bin/python3
import collections,json,pathlib
R=pathlib.Path(__file__).resolve().parent
CASES={'shallow':'load-fast-kernel','deep':'load-l5-body-kernel','A':'workload-a-kernel'}
def category(row):
 u='\n'.join(row['user_symbols']);k='\n'.join(row['kernel_symbols']);comm=row['comm']
 if 'ApplyWriteBackpressure' in u:return ('foreground_backpressure','Foreground callers wait for memtable/L0/compaction capacity to become available.')
 if 'ExactIO' in u and 'StreamingRouteJournal' in u:
  return ('journal_read' if '.constprop.0' in u else 'journal_write','Journal read waits on storage completion; journal Seal write retains domain append ownership until completion/publication.')
 if 'ScatterStreamingProducerBlock' in u and 'ExactIO' not in u and ('futex' in k or 'mutex' in u):return ('domain_append_lock','Producer waits for another producer to release the domain append mutex; owner can synchronously write a full journal block.')
 if 'AsyncPageWriter::Run' in u and 'pthread_cond_wait' in u:return ('writer_idle','Writer waits for a producer to enqueue data; exclude from producer I/O stalls.')
 if 'CompactionRoutePipeline::WorkerMain' in u and 'pthread_cond_wait' in u:return ('route_worker_idle','Route worker waits for an admitted work item; batching/visibility/admission dependencies determine readiness.')
 if 'PageWritePool' in u and 'pthread_cond_wait' in u:return ('page_writer_idle','Page writer waits for queued work; exclude from producer I/O stalls.')
 if 'AsyncPageWriter::Acquire' in u:return ('writer_buffer_availability','Producer waits for writer completion and buffer return.')
 if 'AsyncPageWriter::Drain' in u:return ('writer_drain','Producer waits for previously queued writes to complete.')
 if 'CompactionReadPipeline::Wait' in u:return ('compaction_read_completion','Producer waits for a read submitted/completed by compaction I/O worker and io_uring workers.')
 if 'ExactIO' in u:
  return ('storage_read' if '.constprop.0' in u else 'storage_write','Synchronous storage syscall waits for device completion; caller chain identifies data/metadata owner.')
 if any(x in u for x in ('IoScheduler::','IoScope::','IoAdmission')):return ('io_admission','Caller waits inside I/O admission; source and owner require stack-specific examination.')
 if comm=='ycsb' and any(x in k for x in ('io_schedule','blkdev_direct_IO','iomap_dio_rw')):return ('foreground_device_read','Foreground direct-I/O wait; device completion releases the caller.')
 if comm.startswith('iou-'):return ('io_uring_worker','Kernel io_uring worker; user stack unavailable by design.')
 return ('other','Inspect preserved stack; no owner inferred from a generic wait site.')
result={}
for name,folder in CASES.items():
 P=R/folder
 if not(P/'summary.json').exists():continue
 s=json.loads((P/'scheduler.json').read_text());m=json.loads((P/'metadata.json').read_text());summary=json.loads((P/'summary.json').read_text());factor=m['stack_sample_one_in'];groups=collections.defaultdict(collections.Counter);c=collections.defaultdict(collections.Counter);details={};examples=collections.defaultdict(list)
 for row in s['threads'].values():
  for k in ('running','blocked','runnable'):groups[row['comm']][k]+=row[k]
 for row in s['stacks']:
  key,note=category(row);details[key]=note;c[key]['sampled_events']+=row['count'];c[key]['sampled_blocked_ns']+=row['blocked'];c[key]['sampled_runnable_ns']+=row['runnable'];c[key]['sampled_unknown_ns']+=row['unknown']
  if row['blocked']>0:examples[key].append(dict(comm=row['comm'],tid=row['tid'],sampled_events=row['count'],sampled_blocked_seconds=row['blocked']/1e9,user_frames=row['user_symbols'],kernel_frames=row['kernel_symbols']))
 rows=[]
 for k,v in c.items():rows.append(dict(category=k,dependency=details[k],**v,expanded_blocked_seconds_estimate=v['sampled_blocked_ns']*factor/1e9,largest_sampled_stacks=sorted(examples[k],key=lambda x:x['sampled_blocked_seconds'],reverse=True)[:3]))
 result[name]=dict(packet=str(P),started_utc=m['started_utc'],seconds=m['capture_seconds'],cpu_equivalent=summary['cpu_equivalent'],runnable_equivalent=summary['runnable_equivalent'],io=summary['io'],average_dispatched_concurrency=summary['average_dispatched_concurrency'],worker_time_ns={k:dict(v) for k,v in groups.items()},sample_factor=factor,wait_categories=sorted(rows,key=lambda x:x['sampled_blocked_ns'],reverse=True),diagnostics=m['diagnostics'])
report=dict(phases=result,limitations=['Random stack samples identify dependency locations; expanded seconds are estimates, not exact critical-path durations.','Idle worker time is distinct from producer waiting, and overlapping thread times are not additive wall-clock delay.','Initial incomplete waits are absent. Completed sampled waits and block request measurements retain explicit coverage counts.','Historical shallow unknown-tail counter is excluded because exited threads were previously included; captured CPU/blocked/runnable values remain usable.','BPF instrumentation overhead is part of these diagnostic windows; these measurements do not constitute a clean performance score.','Device dispatch residence omits application-side admission and queueing. Request merges/splits and syscall submissions are distinct.'])
(R/'kernel-phase-comparison.json').write_text(json.dumps(report,indent=2)+'\n')
for n,r in result.items():
 print(n,'CPU',round(r['cpu_equivalent'],2),'runnable',round(r['runnable_equivalent'],2),'GBs',round(sum(x['GB_per_sec'] for x in r['io'].values()),3),'QD',round(r['average_dispatched_concurrency'],2))
 print([(x['category'],round(x['expanded_blocked_seconds_estimate'],2)) for x in r['wait_categories'][:9]])
