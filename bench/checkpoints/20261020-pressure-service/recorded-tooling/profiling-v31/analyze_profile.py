#!/usr/bin/env python3
"""Attribute an existing bounded profile; never attach to the running engine."""
import collections
import json
from pathlib import Path
import re
import subprocess
import sys

P = Path(__file__).resolve().parent
label = sys.argv[1]
decision = json.loads((P / (label + '-decision.json')).read_text())
pid = decision['identity']['native_pid']
binary = '/mnt/ebs-archive/axiom-partition-result-alignment-v29-bin/ycsb'
maps = (P / (label + '-maps.txt')).read_text().splitlines()
base = next(int(l.split()[0].split('-')[0], 16) - int(l.split()[2], 16)
            for l in maps if l.endswith(binary))
groups = collections.Counter()
tops = collections.defaultdict(collections.Counter)
pace = collections.Counter()
partition = collections.Counter()
pace_kernel = collections.Counter()
pace_total = 0
native_total = other_total = 0
stacks = (P / (label + '-stacks.txt')).read_text().split('\n\n')
for stack in stacks:
    lines = stack.strip().splitlines()
    if not lines:
        continue
    h = re.match(r'(.+) (\d+)/(\d+) [\d.]+:', lines[0])
    if not h:
        continue
    if int(h[2]) != pid:
        other_total += 1
        continue
    group = h[1].strip()
    frames = []
    for l in lines[1:]:
        m = re.match(r'\s*([0-9a-f]+) (.*)', l)
        if m:
            frames.append((int(m[1], 16), m[2]))
    if not frames:
        continue
    native_total += 1
    groups[group] += 1
    tops[group][frames[0][1]] += 1
    engine = next(((i, ip) for i, (ip, name) in enumerate(frames)
                   if name.endswith('(' + binary + ')')), None)
    if any('ApplyWriteBackpressure' in name or 'BatchedWritePacer' in name
           for ip, name in frames):
        pace_total += 1
        if engine:
            i, ip = engine
            pace[ip - base - bool(i)] += 1
        if any('futex' in name for ip, name in frames):
            pace_kernel[frames[0][1]] += 1
    if group == 'axiom-part' and engine:
        i, ip = engine
        partition[ip - base - bool(i)] += 1

addresses = sorted(set(pace) | set(partition))
decoded = subprocess.run(['addr2line', '-a', '-f', '-C', '-i', '-e', binary],
    input=''.join(hex(a) + '\n' for a in addresses), text=True,
    capture_output=True, check=True).stdout
(P / (label + '-address-lines.txt')).write_text(decoded)
inline = {}
address = None
for line in decoded.splitlines():
    if re.fullmatch(r'0x[0-9a-f]+', line):
        address = int(line, 16)
        inline[address] = []
    elif address is not None:
        inline[address].append(line)

def lines_for(counts):
    by_line = collections.Counter()
    detail = []
    for address, n in counts.most_common():
        chain = inline.get(address, [])
        by_line[tuple(chain[:2])] += n
        detail.append({'offset': hex(address), 'samples': n, 'inline': chain})
    return {'first_inline': [{'samples': n, 'location': list(k)}
                            for k, n in by_line.most_common()], 'addresses': detail}

result = {'native_pid': pid, 'native_samples': native_total,
          'other_process_samples': other_total, 'worker_samples': dict(groups),
          'worker_top': {g: c.most_common(15) for g, c in tops.items()},
          'pacing_inclusive_samples': pace_total,
          'pacing_with_futex': pace_kernel.most_common(),
          'pacing_lines': lines_for(pace), 'partition_lines': lines_for(partition),
          'limitations': ['CPU samples measure executing time, not elapsed blocked time.',
                         'Return addresses are shifted one byte before inline attribution.',
                         'Different compaction positions are not paired speedup measurements.']}
(P / (label + '-analysis.json')).write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps({k: result[k] for k in ['native_samples', 'worker_samples',
      'pacing_inclusive_samples', 'pacing_with_futex']}, indent=2))
print('Pacing', result['pacing_lines']['first_inline'][:12])
print('Partitions', result['partition_lines']['first_inline'][:8])
