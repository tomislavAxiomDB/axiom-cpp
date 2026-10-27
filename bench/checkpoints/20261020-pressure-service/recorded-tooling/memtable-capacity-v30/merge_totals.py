#!/usr/bin/env python3
"""Count merge work and independently check completed-job log coverage."""
import collections
import re

def summarize(path):
    totals=collections.defaultdict(lambda:dict(parsed_plans=0,input_bytes=0,completed_jobs=0))
    pending=None;phase='load';repaired=[];unresolved=[]
    def record(out,work,which):
        level=0 if out<32 else 1+(out-32)//8
        row=totals[which+'/L'+str(level)]
        row['parsed_plans']+=1;row['input_bytes']+=work
    for number,line in enumerate(path.open(),1):
        if line.startswith('Load throughput'):phase='workload'
        if 'cooperative-plan' in line:
            match=re.search(r'cooperative-plan out=bucket-(\d+) tasks=',line)
            if match:
                if pending:unresolved.append(pending)
                out=int(match[1]);work=re.search(r'input-work-bytes=(\d+) reader-prefetch=',line[match.end():])
                if work:record(out,int(work[1]),phase);pending=None
                else:pending=dict(out=out,line=number,phase=phase)
        elif pending:
            # The observed split is at the start of tasks; a complete numeric
            # continuation is required, never an arbitrary nearby byte field.
            work=re.match(r'^\d+ workers=\d+ weighted-boundaries=\d+ active-ranges=\d+ input-work-bytes=(\d+) reader-prefetch=',line)
            if work:
                record(pending['out'],int(work[1]),pending['phase'])
                repaired.append(dict(**pending,continuation_line=number,input_bytes=int(work[1])))
                pending=None
            elif number-pending['line']>3:
                unresolved.append(pending);pending=None
        if ' phases:' in line:
            match=re.search(r'merge bucket-(\d+) phases:',line)
            if match:
                out=int(match[1]);level=0 if out<32 else 1+(out-32)//8
                totals[phase+'/L'+str(level)]['completed_jobs']+=1
    if pending:unresolved.append(pending)
    return dict(by_phase_and_destination=dict(totals),repaired_split_records=repaired,
        unresolved_split_records=unresolved,
        scope='Input SST page bytes counted once per planned merge. Completed-job lines independently check coverage; jobs may complete in a later phase. Interleaved logs can leave unresolved records.')
