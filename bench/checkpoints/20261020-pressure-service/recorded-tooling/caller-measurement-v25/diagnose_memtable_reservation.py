#!/usr/bin/env python3
"""Reproduce typical load flush capacity from unchanged budgets and source accounting."""
import json
from pathlib import Path

R = Path(__file__).resolve().parent
grant = 127401984  # Observed minimum grant in both completed load logs.
shards = 16       # Both logs adapt from 32 to the 16 load callers.
workspace = grant // 1024 // 4096 * 4096  # AdditionalFlushWorkspaceBytes.
logical = grant // shards
limit = (grant-workspace) // shards
slots = 1024
while slots < int((logical//128)/0.7)+1:
    slots *= 2
directories = (max(slots, logical//32)+64+64+4095)//4096
rows=[]
for name, reserve, batch in [('september',False,0),
                              ('reservation_only',True,0),('current',True,64)]:
    def charge(n):
        # LP64 layout: OrderEntry12, OrderRun32, OrderAllocator24,
        # shared-control estimate80, OrderIndexState72. The reserve is the
        # implementation's conservative charge, not an allocation measurement.
        index = 24*n+((n+511)//512+1)*144+304 if reserve else 0
        return ((142*n+4095)//4096)*4096 + ((n+4095)//4096)*4096*32 + \
            slots*4 + directories*8 + n*8 + index + batch
    n=0
    while charge(n+1)<=limit:
        n+=1
    rows.append({'case':name,'records_per_shard':n,'records_per_set':n*shards,
                 'charged_bytes':charge(n),'next_record_charge':charge(n+1)})
assert [row['records_per_set'] for row in rows]==[652576,573664,573664]
result={'grant_bytes':grant,'steady_load_shards':shards,'flush_workspace_bytes':workspace,
        'per_shard_limit_bytes':limit,'slot_capacity':slots,'directory_entries':directories,
        'key_bytes':8,'encoded_value_bytes':134,'rows':rows,
        'observed_median_flush_records':{'september':652576,'current':573664},
        'conclusion':'Adding only the ordered-index reservation reproduces both observed median flush sizes exactly. This establishes the capacity effect, not its full CPU or throughput contribution.',
        'sources':['include/memtable.h: OrderIndexReserveBytes, WouldExceedResidentLimit, MemtableArena',
                   'src/memtable.cpp: SlotCapacity, RecordCapacity',
                   'src/database.cpp: AllocateMemtableSet',
                   'include/flush_workspace.h: AdditionalFlushWorkspaceBytes',
                   'third_party/YCSB-cpp/axiom/axiom_db.cc: Encode',
                   'geometric-v24-cpu-accounting.json'],
        'limits':['Model of the common minimum-grant, 16-shard, unique-insert load batches; initial larger grants and final partial batches differ.',
                  'No memory budget or engine setting was changed. Reserving index merge output remains required for scan progress.']}
for dest in [R,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
             Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')]:
    (dest/'geometric-v24-memtable-reservation-diagnosis.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(result,indent=2))
