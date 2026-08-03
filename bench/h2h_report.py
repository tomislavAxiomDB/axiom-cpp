#!/usr/bin/env python3
"""Build the axiom-vs-RocksDB table from the matrix logs.

Rates are computed ONE way for both engines: a completed-work counter divided by the
measured duration of the phase that did the work. Not window means -- axiom's churn windows
run past `churn done` into the drain, so averaging them silently mixes a zero-write phase
into the write rate and understates it (that error produced a 1.38x read gap earlier today
that was really 1.06x).

Every row states its own units. Ops/s is only comparable because the harnesses were made
byte-identical in record layout (24B key + [16,128] value, mean 96B); before that fix
RocksDB moved 1.75x more logical bytes per op.
"""
import glob, os, re, sys

def rd(p):
    return open(p, errors='replace').read()

def axiom(t):
    """axiom churn-test log -> phase rates."""
    w = re.findall(r'\[([0-9.]+) s\] w/s=(\d+) r/s=(\d+)', t)
    if not w:
        return None
    done = re.search(r'\[([0-9.]+) s\] churn done \((\d+) live keys\)', t)
    reads = re.search(r'churn reads: (\d+)', t)
    loaded = re.findall(r'\[([0-9.]+) s\] loaded (\d+)/(\d+)', t)
    if not (done and reads and loaded):
        return None
    load_end = float(loaded[-1][0]);  n_load = int(loaded[-1][2])
    churn_t0 = float(w[0][0]);        churn_t1 = float(done.group(1))
    dur = churn_t1 - churn_t0
    amp = re.search(r'space amp ([0-9.]+)x', t)
    return dict(load_s=load_end, load_rate=n_load / load_end,
                churn_s=dur, churn_w=n_load / dur, churn_r=int(reads.group(1)) / dur,
                wall=churn_t1, amp=float(amp.group(1)) if amp else None,
                reads_total=int(reads.group(1)),
                ok='stale reads 0' in t and 'concurrent misses: 0' in t)

def rocks(t):
    """rocks_churn log -> phase rates."""
    r = re.search(r'RESULT reads=(\d+) read_hits=(\d+) writes=(\d+) wall=([0-9.]+)s '
                  r'sst_bytes=(\d+) est_keys=(\d+)', t)
    if not r:
        return None
    w = re.findall(r'\[([0-9.]+) s\] w/s=(\d+) r/s=(\d+)', t)
    done = re.search(r'\[([0-9.]+) s\] churn done', t)
    if not (w and done):
        return None
    # Load phase is the prefix of windows reporting zero reads (readers start after load).
    load_win = [x for x in w if int(x[2]) == 0]
    load_end = float(load_win[-1][0]) if load_win else 0.0
    churn_t1 = float(done.group(1))
    dur = churn_t1 - load_end
    total_w = int(r.group(3))
    return dict(load_s=load_end, load_rate=(total_w / 2) / load_end,
                churn_s=dur, churn_w=(total_w / 2) / dur, churn_r=int(r.group(1)) / dur,
                wall=float(r.group(4)), sst=int(r.group(5)),
                reads_total=int(r.group(1)),
                ok=r.group(1) == r.group(2))

def main():
    rows = []
    for p in sorted(glob.glob('/root/axiom-cpp/bench/results/h2h_*.log')):
        tag = os.path.basename(p)[4:-4]
        if tag == 'driver':
            continue
        t = rd(p)
        d = (axiom if tag.startswith('ax') else rocks)(t)
        rows.append((tag, d))
    if not rows:
        sys.exit('no arms yet')
    print(f'{"arm":14s} {"load put/s":>11s} {"churn op/s":>11s} {"churn get/s":>12s} '
          f'{"wall s":>8s} {"reads":>12s}  ok')
    for tag, d in rows:
        if not d:
            print(f'{tag:14s} {"(incomplete)":>11s}')
            continue
        print(f'{tag:14s} {d["load_rate"]:11,.0f} {d["churn_w"]:11,.0f} '
              f'{d["churn_r"]:12,.0f} {d["wall"]:8.1f} {d["reads_total"]:12,d}  '
              f'{"yes" if d["ok"] else "NO"}')
    done = {t: d for t, d in rows if d}
    base = done.get('ax_matched')
    if base:
        print('\nratios vs ax_matched (>1 = axiom faster)')
        for tag, d in done.items():
            if tag == 'ax_matched':
                continue
            print(f'  {tag:14s} load {base["load_rate"]/d["load_rate"]:5.2f}x   '
                  f'churn-w {base["churn_w"]/d["churn_w"]:5.2f}x   '
                  f'churn-r {base["churn_r"]/d["churn_r"]:5.2f}x   '
                  f'wall {d["wall"]/base["wall"]:5.2f}x')

if __name__ == '__main__':
    main()
