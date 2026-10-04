import json
runs=[('v5 repeat vh0o81n9','/home/ubuntu/axiom-lifetime-repeat.20261004.vh0o81n9/growth.growth-vh0o81n9/runs/axiom-on-growth-vh0o81n9'),
('v4 repeat vdpeyybi','/home/ubuntu/axiom-payback-repeat.20261003.vdpeyybi/growth.growth-vdpeyybi/runs/axiom-on-growth-vdpeyybi'),
('lifetime v5 njqxdgpg','/home/ubuntu/axiom-lifetime-run.20261003.njqxdgpg/growth.growth-njqxdgpg/runs/axiom-on-growth-njqxdgpg'),
('payback v4 clr6tdyu','/home/ubuntu/axiom-payback-run.20261003.clr6tdyu/growth.growth-clr6tdyu/runs/axiom-on-growth-clr6tdyu'),
('relief v3 ul_6z5ic','/home/ubuntu/axiom-relief-run.20261003.ul_6z5ic/growth.growth-ul-6z5ic/runs/axiom-on-growth-ul-6z5ic'),
('fgpace v2 fh20szte','/home/ubuntu/axiom-fgpace-run.20261002.fh20szte/growth.growth-fh20szte/runs/axiom-on-growth-fh20szte'),
('pace v1 744t252t','/home/ubuntu/axiom-pace-run.20261002.744t252t/growth.growth-744t252t/runs/axiom-on-growth-744t252t'),
('noadm d91kon_7','/home/ubuntu/axiom-noadm-run.20261002.d91kon_7/growth.growth-d91kon-7/runs/axiom-on-growth-d91kon-7'),
('smooth2 32nb_o6x','/home/ubuntu/axiom-smooth2-run.20261002.32nb_o6x/growth.growth-32nb-o6x/runs/axiom-on-growth-32nb-o6x'),
('FPR5 44fm254c','/home/ubuntu/axiom-fpr5-run.20261001.44fm254c/growth.growth-44fm254c/runs/axiom-on-growth-44fm254c'),
('L0fix pkljpskx','/home/ubuntu/axiom-l0fix-run.20261001.pkljpskx/growth.growth-pkljpskx/runs/axiom-on-growth-pkljpskx'),
('C2 g5uh29i0','/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0'),
('C2rep 3t5nfqc0','/home/ubuntu/axiom-c2-repeat.20260929.3t5nfqc0/growth.growth-3t5nfqc0/runs/axiom-on-growth-3t5nfqc0'),
('orig x0nnr9_k','/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k'),
('Rocks','/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/rocks-growth-x0nnr9-k'),
('Splinter','/home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu/growth.growth-ogp8nabu/runs/splinter-growth-ogp8nabu')]
S={n:json.load(open(p+'/summary.json')) for n,p in runs}
names=['100k','200k','350k','500k','r350k','r200k']
print('load/s, RSS:')
for n,_ in runs:
    d=S[n]; w=d['whole_process_resources']; c=d['complete']
    rej=sum(p['rejected'] for p in d['phases']); comp=sum(p['completed'] for p in d['phases'])
    print(f"  {n:18} load {d['load_inserts_s']/1e6:.3f}M/s  rss {w['Maximum resident set size (kbytes)']/2**20:.3f} GiB  completed {comp/1e6:.1f}M rejected {rej/1e6:.1f}M  hash {c['offered_stream_hash']} valid {d['validation']}")
for metric in ('mean','p99','p999'):
    print(f'\nGet {metric} (ms) by phase')
    print('  '+' '*18+''.join(f'{x:>10}' for x in names))
    for n,_ in runs:
        d=S[n]
        print('  '+f'{n:18}'+''.join(f"{d['phases'][i]['offered_metrics']['READ']['response'][metric+'_us']/1e3:10.2f}" for i in range(6)))
print('\nrejection % by phase')
for n,_ in runs:
    d=S[n]; print('  '+f'{n:18}'+''.join(f"{d['phases'][i]['rejection_fraction']*100:10.3f}" for i in range(6)))
print('\nwithin-deadline tx/s by phase')
for n,_ in runs:
    d=S[n]; print('  '+f'{n:18}'+''.join(f"{d['phases'][i]['within_deadline_tx_s']/1e3:9.1f}k" for i in range(6)))
