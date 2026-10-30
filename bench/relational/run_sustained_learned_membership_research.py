#!/usr/bin/env python3
"""Sustained-turnover check using the qualified, unchanged retained-model binary.

Only mutation count grows: 16,000 mutations on 8,000 initial entries, with all
other model, merge, allocator and query settings retained. Three nonlinear seeds
answer whether coverage survives substantial turnover rather than merely keeping
initial-generation survivors. No comparison against a different trace is implied.
"""
import run_retained_learned_membership_research as runner

original_config = runner.config

def config(dataset, seed):
    result = original_config(dataset, seed)
    result['mutations'] = 16_000
    return result

def matrix(mode):
    if mode != 'full':
        raise ValueError('Sustained trace only supports the explicit full fixture')
    return [config('nonlinear_bytes', seed) for seed in runner.SEEDS]

runner.config = config
runner.matrix = matrix
runner.SOURCE_NAMES += ('bench/relational/run_sustained_learned_membership_research.py',)
if __name__ == '__main__':
    raise SystemExit(runner.main())
