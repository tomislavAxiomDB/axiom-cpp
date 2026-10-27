#!/usr/bin/env python3
"""Derive the smallest aligned grants restoring September's row capacities."""
import json
from pathlib import Path

ALIGNMENT = 32 * 4096
OLD_BUDGET = 637534208
OLD_PREFERRED = 32 * 11960320

def capacity(grant, shards, current):
    logical = grant // shards
    workspace = grant // 1024 // 4096 * 4096
    limit = (grant - workspace) // shards
    slots = 1024
    while slots < int((logical // 128) / .7) + 1:
        slots *= 2
    directories = (max(slots, logical // 32) + 128 + 4095) // 4096
    def charge(n):
        index = 24*n + ((n+511)//512+1)*144 + 304 if current else 0
        return ((142*n+4095)//4096)*4096 + ((n+4095)//4096)*4096*32 + \
            slots*4 + directories*8 + n*8 + index + (64 if current else 0)
    low, high = 0, logical
    while low < high:
        middle = (low + high + 1) // 2
        if charge(middle) <= limit:
            low = middle
        else:
            high = middle - 1
    return dict(grant_bytes=grant, shards=shards, logical_bytes_per_shard=logical,
                resident_limit_per_shard=limit, slots_per_shard=slots,
                record_directory_entries=directories, records_per_shard=low,
                records_per_set=low*shards, charged_bytes=charge(low),
                next_record_charge=charge(low+1), flush_workspace_bytes=workspace)

def restore(old_grant, shards):
    old = capacity(old_grant, shards, False)
    grant = old_grant
    while capacity(grant, shards, True)['records_per_set'] < old['records_per_set']:
        grant += ALIGNMENT
    new = capacity(grant, shards, True)
    assert new['records_per_set'] == old['records_per_set']
    assert capacity(grant-ALIGNMENT, shards, True)['records_per_set'] < old['records_per_set']
    return dict(september=old, current=capacity(old_grant, shards, True), restored=new)

def derive():
    minimum = restore(OLD_BUDGET // 5 // ALIGNMENT * ALIGNMENT, 16)
    initial = restore(OLD_PREFERRED, 32)
    budget = 5 * minimum['restored']['grant_bytes']
    preferred = initial['restored']['grant_bytes']
    return dict(minimum=minimum, initial=initial, old_pipeline_bytes=OLD_BUDGET,
                pipeline_bytes=budget, old_preferred_per_shard=OLD_PREFERRED//32,
                preferred_per_shard=preferred//32, pipeline_increase_bytes=budget-OLD_BUDGET,
                pipeline_mib=budget/2**20, pipeline_increase_percent=100*(budget/OLD_BUDGET-1),
                assumptions=['8-byte key and 134-byte encoded value, unique insert load.',
                    '16 steady load shards; 32 initial shards; five minimum generations.',
                    'Same fixed slots, record blocks, page-rounded arena and snapshot/index accounting as frozen v29.',
                    'Exact common minimum and initial preferred capacities; intermediate dynamic grants depend on run timing.'])

if __name__ == '__main__':
    result = derive()
    Path(__file__).with_name('capacity-model.json').write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(result, indent=2))
