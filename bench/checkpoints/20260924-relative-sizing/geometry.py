#!/usr/bin/env python3
"""Read-only completed run populations, including stable-value folds.

For stable folds route-flip keys counts route work, NOT output records. Use
the exact selected-value conservation count instead. Never read DB/TRL files.
"""
import argparse
import json
import pathlib
import re

def analyze(root):
    runs, stable_counts, levels = {}, {}, {}
    bases, missing, folds, deepenings = [], [], [], []
    load_end = None
    def snapshot():
        return [dict(tier=t, physical_base=b, runs=sorted(
            [dict(id=i,**v) for i,v in runs.items() if b<=i<(l0 if t==0 else b+fanout)],
            key=lambda v:v['born_line'])) for t,b in enumerate(bases)]
    with (root/'run.log').open() as stream:
        for n,line in enumerate(stream,1):
            if line.startswith('AXIOM_CONFIG '):
                fields=dict(re.findall(r'(\w+)=(\S+)',line))
                fanout=int(fields['lsm_k_general'])
                l0=int(fields['lsm_k_l0'])*int(fields['l0_max_generations'])
                bases=[0,l0,l0+fanout]
            if '[config] rolling_cohorts=1' in line: raise ValueError('old cohort rotation unsupported')
            if line.startswith('Run threads:') and load_end is None: load_end=snapshot()
            m=re.search(r'\[axiom-flush-ranges\] subject=bucket-(\d+) .*? records=(\d+) ',line)
            if m: runs[int(m[1])]=dict(records=int(m[2]),born_line=n,count_source='flush')
            m=re.search(r'destination-fold route conservation out=bucket-(\d+) .*? resident-remaining=(\d+) stable-value=1\b',line)
            if m: stable_counts[int(m[1])]=int(m[2])
            m=re.search(r'\[tiering\] route-flip sweep: bucket-(\d+) keys=(\d+)\b',line)
            if m:
                output=int(m[1]); stable=output in stable_counts
                runs[output]=dict(records=stable_counts.pop(output,int(m[2])),born_line=n,
                    count_source='stable-conservation' if stable else 'route-flip-output')
            m=re.search(r'\[tiering\] free-inputs((?: bucket-\d+)+) \(out=bucket-\d+\)',line)
            if m:
                for i in map(int,re.findall(r'bucket-(\d+)',m[1])):
                    if i not in runs: missing.append(dict(line=n,input=i))
                    runs.pop(i,None)
            m=re.search(r'rolling-bottom-deepen source-tier=(\d+) new-tier=(\d+)',line)
            if m:
                assert len(bases)==int(m[2]), 'missing depth event'
                deepenings.append(dict(line=n,source_tier=int(m[1]),before=snapshot()))
                bases.append(bases[-1]+fanout)
            if 'preterminal-fold-commit ' in line or 'upper-resident-fold-commit ' in line:
                folds.append(dict(line=n,event=line.strip()))
            m=re.match(r'^\[axiom-routing-level\] level=(\d+) entries=(\d+) bsp=(\d+) lookahead=(\d+) contract_k=(\d+) packed_bpe=(\d+) value_width_min=(\d+) value_width_max=(\d+)',line)
            if m:
                v=dict(zip(('level','entries','bsp','lookahead','contract_k','packed_bpe','width_min','width_max'),map(int,m.groups())))
                v.update(known_k_min=v['bsp']+v['width_min'],known_k_max=v['bsp']+v['width_max'])
                levels[v['level']]=v
    latest=snapshot(); final=[]
    if levels:
        generations=len(levels)-len(bases)+1
        for tier in latest[1:]:
            index=generations+(tier['physical_base']-l0)//fanout
            records=sum(r['records'] for r in tier['runs'])
            final.append(dict(**tier,routing=levels[index],reconstructed_records=records,
                matches_routing=records==levels[index]['entries']))
    return dict(root=str(root),load_end=load_end,latest=latest,final_non_l0=final,
        deepenings=deepenings,resident_fold_commits=folds,missing_logged_inputs=missing,
        caveats=['Completed populations, not in-flight ownership.',
            'Interleaved or missing native log records require final routing-count validation.',
            'Stable-value route-flip work counts are not output record counts.'])

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__); p.add_argument('root',type=pathlib.Path)
    print(json.dumps(analyze(p.parse_args().root),indent=2))
