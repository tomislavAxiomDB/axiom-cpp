#!/usr/bin/env python3
"""Compact read-only view of the active detached repair campaign."""
import json
import pathlib
import subprocess
import sys

root = pathlib.Path(sys.argv[1])
state = json.loads((root / 'campaign-status.json').read_text())
print('campaign', state['state'], 'completed', ','.join(state.get('completed', {})))
if state['state'] != 'COMPLETE':
    arm = state.get('active_arm')
    result = state.get('result_dir')
    if result:
        p = json.loads(subprocess.check_output(
            ['python3', '-B', str(root / 'live_full.py'), result], text=True))
        print(p['utc'], arm, p.get('phase', 'PREPARATION'),
              f"{p.get('operations', 0)/1e9:.6f}B",
              f"{p.get('cumulative_Mops', 0):.6f}M/s",
              f"recent={p.get('recent_Mops', 0):.6f}M/s",
              f"RSS/HWM={p.get('rss_GiB', 0):.3f}/{p.get('HWM_GiB', 0):.3f}GiB",
              f"loan={p.get('loan_MiB', 0):.3f}MiB",
              f"memtable={p.get('memtable_reserved_MiB', 0):.3f}MiB",
              f"reclaims={p.get('write_reclaims', 0)}/{p.get('reclaim_s', 0):.3f}s")
        if p.get('final_metrics'):
            print('phase_totals', p['final_metrics'])
    if state.get('error'):
        print('ERROR', state['error'])
