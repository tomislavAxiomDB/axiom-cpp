#!/usr/bin/env python3
"""Explicit cache-only candidates atop the existing96-worker rate-grid recipe."""
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE / 'offered_campaign.py').exists():
    sys.path.insert(0, str(HERE.parent / '20260926-offered-load'))
import offered_campaign as c

CACHE_BYTES = {
    'intermediate': {'axiom': 4 * 2**30, 'rocks': 2 * 2**30, 'splinter': 10 * 2**30},
    'larger': {'axiom': 8 * 2**30, 'rocks': 6 * 2**30, 'splinter': 14 * 2**30},
}


def configure(root, profile, point):
    assert point in CACHE_BYTES and profile in c.GRIDS
    c.configure(root, profile)
    axiom, rocks, splinter = c.inputs.axiom_runner, c.inputs.rocks_runner, c.inputs.splinter_runner
    capacities = CACHE_BYTES[point]
    def adjust(text, engine):
        capacity = capacities[engine]
        if engine == 'axiom':
            text = c.inputs.replace_once(text, 'axiom.page_cache_bytes=65536',
                                         f'axiom.page_cache_bytes={capacity}')
            text = c.inputs.replace_once(text, 'verify_cache_mode.py" "$result" "$sharing"',
                                         f'verify_cache_mode.py" "$result" "$sharing" --floor-bytes {capacity}')
        elif engine == 'rocks':
            text = c.inputs.replace_once(text, 'rocksdb.cache_size=65536',
                                         f'rocksdb.cache_size={capacity} -p rocksdb.cache_shard_bits=6')
        else:
            text = c.inputs.replace_once(text, 'splinterdb.cache_mb=6144',
                                         f'splinterdb.cache_mb={capacity // 2**20}')
            text = c.inputs.replace_once(text, r'cache_bytes=6442450944\n', rf'cache_bytes={capacity}\n')
        suffix = f' --cache-bytes {capacity}' + (' --cache-shard-bits 6' if engine == 'rocks' else '')
        return c.inputs.replace_once(text, '--engine ' + engine + ' --records',
                                     '--engine ' + engine + suffix + ' --records')
    c.inputs.axiom_runner = lambda: adjust(axiom(), 'axiom')
    c.inputs.rocks_runner = lambda r: adjust(rocks(r), 'rocks')
    c.inputs.splinter_runner = lambda: adjust(splinter(), 'splinter')
