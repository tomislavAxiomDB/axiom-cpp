#!/usr/bin/env python3
"""Summarize existing complete Axiom telemetry; no database access or rerun."""
import csv
import json
import pathlib
import re

ROOTS = [
    pathlib.Path('/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k'),
    pathlib.Path('/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0'),
]


def analyze(root):
    summary=json.loads((root/'summary.json').read_text())
    assert summary['validation']=='PASS'
    epoch=summary['epoch']['unix_us']
    with (root/'routing-samples.tsv.scans.tsv').open() as f:
        rows=list(csv.DictReader(f,delimiter='\t'))
    boundaries=[min(rows,key=lambda r:abs(int(r['unix_us'])-epoch-seconds*1000000))
                for seconds in range(0,7201,1200)]
    errors=[(int(row['unix_us'])-epoch-seconds*1000000)/1e6
            for row,seconds in zip(boundaries,range(0,7201,1200))]
    assert max(map(abs,errors))<2,'scan sample boundary coverage'
    def delta(a,b):
        out={k:int(b[k])-int(a[k]) for k in ('scans','runs','pages','scan_io_bytes',
                                             'cmp_read_bytes','cmp_write_bytes')}
        assert min(out.values())>=0
        out.update(pages_per_scan=out['pages']/out['scans'],runs_per_scan=out['runs']/out['scans'])
        return out
    with (root/'routing-samples.tsv').open() as f:
        routes=list(csv.DictReader(f,delimiter='\t'))
    terminal=routes[-1]
    assert terminal['exact']=='1' and terminal['physical_accounting_valid']=='1'
    route={k:terminal[k] for k in ('entries','bytes_without_fences','bytes_with_fences',
        'bpe_without_fences','fence_bpe_physical','route_scratch_reserved_bytes',
        'route_map_debt_reserved_bytes','route_map_transient_reserved_bytes')}
    io={}
    fpr=None
    with (root/'run.log').open() as f:
        for line in f:
            if line.startswith('[axiom-io-cleanup]'):
                fields=dict(re.findall(r'([\w-]+)=([^\s]+)',line))
                label=fields.pop('class')
                io[label]={k:int(v) for k,v in fields.items()}
            if line.startswith('[axiom-routing-fpr]'):
                fpr=dict(re.findall(r'([\w-]+)=([^\s]+)',line))
    return dict(root=str(root),boundary_offset_s=errors,
        phases=[delta(a,b) for a,b in zip(boundaries,boundaries[1:])],
        workload=delta(boundaries[0],boundaries[-1]),terminal_tiers=boundaries[-1]['tiers'],
        terminal_route=route,negative_query_probe=fpr,cleanup_io=io,
        caveat='Cumulative telemetry at nearest phase boundaries, not exact operation-aligned I/O; offsets are reported.')


if __name__=='__main__':
    print(json.dumps([analyze(root) for root in ROOTS],indent=2))
