#!/usr/bin/env python3
"""Decompose the cmp-idle read gap from measured arms only.

The question this settles: our foreground reads run 184.9 MiB/s at 168.8us/read during
compaction-idle windows, while fio on the same device was quoted at 364 MiB/s. Four
candidate causes, applied multiplicatively, each sourced from a MEASURED arm rather than
assumed:

  1. FOOTPRINT   fio's 364 was a 4G random range; our dataset is ~40GB.  H1, ceiling_truth
  2. WRITE LOAD  fio's read-only arm carries no concurrent writes; we always do.  H2
  3. READER CPU  each of our 8 Gets spends ~18us off-device, which lowers the effective
                 device queue depth to 8*D/(C+D) by Little's law -- a ring cannot fix this,
                 the callers are synchronous by interface contract
  4. RESIDUAL    whatever is left is the honest unexplained remainder

Reports the residual explicitly. A decomposition that "explains everything" by construction
explains nothing; the residual is the only part that says whether the model is any good.
"""
import re, sys, statistics as st

CT = '/root/axiom-cpp/bench/results/ct_driver.log'
H2 = '/root/axiom-cpp/bench/results/h2_sched.log'

# Observed in cmp-idle windows of the 100M instrumented run.
OBS_MIBS   = 184.9
OBS_US     = 168.8
READERS    = 8
T_NONDEV_US = 18.0   # corroborated: same model predicted qd 6.44 vs observed 6.4


def medians(path, pat, key):
    """cond -> {k: median, k__min, k__max, n}. Min/max are carried through because the
    within-condition spread is the noise floor every between-condition claim is judged
    against; collapsing to a median alone throws away the only thing that makes the
    comparison honest on a box whose device oscillates 2x."""
    rows = {}
    for m in re.finditer(pat, open(path).read()):
        rows.setdefault(m.group(1), []).append(
            dict(kv.split('=') for kv in m.group(2).split()))
    out = {}
    for c, vs in rows.items():
        d = {'n': len(vs)}
        for k in vs[0]:
            xs = [float(v[k]) for v in vs if k in v]
            d[k] = st.median(xs)
            d[k + '__min'] = min(xs)
            d[k + '__max'] = max(xs)
        out[c] = d
    return out


def main():
    try:
        h1 = medians(CT, r'H1 round=\d+ cond=(\S+)\s+(iops=.*)', 'cond')
        h2 = medians(H2, r'H2 round=\d+ sched=(\S+)\s+(read_iops=.*)', 'sched')
    except FileNotFoundError as e:
        sys.exit(f'missing log: {e}')
    if not h1 or not h2:
        sys.exit(f'no parsed arms (h1={len(h1)} h2={len(h2)}) -- check the logs')

    print('H1 footprint medians')
    for c in ('ded4', 'big4', 'big16', 'big64'):
        if c in h1:
            d = h1[c]
            print(f'  {c:6s} n={d["n"]}  {d["iops"]:8.0f} iops  {d["mibs"]:6.1f} MiB/s  p50 {d["p50"]:5.1f}us')
    print('H2 scheduler medians (4K reads x8 + 300MB/s 64K writes)')
    for s, d in h2.items():
        print(f'  {s:12s} n={d["n"]}  {d["read_iops"]:8.0f} iops  {d["read_mibs"]:6.1f} MiB/s'
              f'  p50 {d["p50"]:5.1f}us  writes {d["write_mibs"]:6.1f} MiB/s')

    base4  = h1['big4']['mibs']     # 4G footprint, read-only  == the "364" regime
    big64  = h1['big64']['mibs']    # matched footprint, read-only
    # Use the BEST scheduler for the write-cost factor: we want the device's capability,
    # not kyber's policy. If a non-default scheduler wins, that is itself a finding.
    best   = max(h2.items(), key=lambda kv: kv[1]['read_iops'])
    mixed4 = best[1]['read_mibs']   # 4G footprint, WITH 300 MiB/s of writes

    f_foot  = big64 / base4                       # measured
    f_write = mixed4 / base4                      # measured, at 4G; assumed separable
    dev_us  = h1['big64']['p50']
    depth   = READERS * dev_us / (T_NONDEV_US + dev_us)
    f_cpu   = depth / READERS                     # Little's law

    pred = base4 * f_foot * f_write * f_cpu
    print('\nDECOMPOSITION  (each factor from a measured arm unless marked)')
    print(f'  start   {base4:7.1f} MiB/s   fio, 4G footprint, read-only')
    print(f'  x{f_foot:5.3f}  {base4*f_foot:7.1f}         matched 64G footprint        MEASURED')
    print(f'  x{f_write:5.3f}  {base4*f_foot*f_write:7.1f}         + 300 MiB/s concurrent writes MEASURED (at 4G; separability assumed)')
    print(f'  x{f_cpu:5.3f}  {pred:7.1f}         + our {T_NONDEV_US:.0f}us/Get off-device CPU: depth {READERS} -> {depth:.2f}   MODEL')
    print(f'  observed{OBS_MIBS:7.1f} MiB/s   cmp-idle windows')
    resid = OBS_MIBS / pred
    print(f'\n  RESIDUAL {resid:5.3f}  ({(resid-1)*100:+.1f}% vs prediction)')
    # A between-scheduler difference only counts if it exceeds the spread each scheduler
    # shows against ITSELF across rounds. On this box the oscillator routinely moves a
    # single arm 30%, so a treatment smaller than the within-condition range is not a
    # treatment -- it is a phase sample wearing a label.
    print(f'  best scheduler for reads under write load: {best[0]}')
    ky = h2.get('kyber')
    if ky:
        spread = max((d['read_iops__max'] - d['read_iops__min']) / d['read_iops']
                     for d in h2.values())
        d = best[1]['read_iops'] / ky['read_iops'] - 1
        print(f'  within-scheduler range (worst condition): {spread*100:.1f}%'
              f'   best-vs-kyber: {d*100:+.1f}%')
        if best[0] == 'kyber':
            print('  -> kyber is the best of the three: H2 REFUTED')
        elif d > spread:
            print(f'  -> {best[0]} beats kyber by more than the noise: H2 SUPPORTED, free knob')
        else:
            print(f'  -> {d*100:+.1f}% does NOT exceed the {spread*100:.1f}% within-condition'
                  ' spread: H2 NOT SEPARABLE from the oscillator, treat as refuted')


if __name__ == '__main__':
    main()
