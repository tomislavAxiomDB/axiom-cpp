#!/usr/bin/env python3
"""Explicit sharing-on/off qualification with the same joint budget/drain gates."""
import csv
import json
import pathlib
import re
import sys

import verify_full_cache as qualified


def verify(root, sharing):
    if sharing:
        return qualified.verify(root)
    text = (root / 'run.log').read_text()
    qualified.require(not re.search(r'maintenance stopped|FATAL:|terminate called|Assertion .*failed|Segmentation fault', text),
                      'fatal diagnostic')
    qualified.require('[config] page_cache_share_pipeline=1' not in text, 'unexpected sharing activation')
    lines = re.findall(r'^\[axiom-cache\] phase=foreground .+$', text, re.M)
    qualified.require(len(lines) == 1, 'foreground cache telemetry')
    cache = qualified.fields(lines[0])
    qualified.require(cache.get('floor_bytes') == '65536' and cache.get('slots') == '16', 'fixed obligatory floor')
    for name in ('elastic_bytes', 'elastic_peak_bytes', 'elastic_control_bytes', 'elastic_grows', 'elastic_shrinks'):
        qualified.require(cache.get(name) == '0', 'sharing-off counter ' + name)
    with (root / 'memory-samples.tsv').open() as stream:
        samples = qualified.check_samples(csv.DictReader(stream, delimiter='\t'))
    for name in ('sampled_peak_loan_bytes', 'charged_peak_loan_bytes', 'write_reclaims', 'write_reclaim_ns'):
        qualified.require(samples[name] == 0, 'sharing-off sampled counter ' + name)
    return dict(validation='PASS', sharing_exercised=False, sharing_enabled=False,
                obligatory_floor_bytes=65536, pipeline_limit_bytes=qualified.PIPELINE,
                foreground=cache, **samples)


if __name__ == '__main__':
    qualified.require(len(sys.argv) == 3 and sys.argv[2] in ('true', 'false'), 'explicit cache mode')
    print(json.dumps(verify(pathlib.Path(sys.argv[1]), sys.argv[2] == 'true'), indent=2))
