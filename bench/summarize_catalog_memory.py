#!/usr/bin/env python3
"""Summarize retained raw-pool catalog populations without opening a device.

The extent-capacity figure models libstdc++ vector growth during Volume::Decode;
it is allocation capacity, not resident memory. Other counts are exact values
from the saved catalog. No estimate here includes allocator retention or RSS.
"""
import argparse
import hashlib
import json
from pathlib import Path


def summarize(path):
    path = Path(path)
    snapshot = json.loads(path.read_text())
    nodes = snapshot['nodes']
    namespaces = {}
    extents = extent_capacity = name_bytes = encoded_bytes = 0
    for name, node in nodes.items():
        namespace = (name.split('/', 1)[0]
                     if '/' in name or (node['directory'] and name != '.')
                     else '(root)')
        counts = namespaces.setdefault(namespace, {'nodes': 0, 'extent_records': 0,
                                                   'logical_bytes': 0})
        allocations = node['allocations']
        count = len(allocations)
        counts['nodes'] += 1
        counts['extent_records'] += count
        counts['logical_bytes'] += node['size']
        extents += count
        extent_capacity += 1 << (count - 1).bit_length() if count else 0
        size = len(name.encode('utf-8'))
        name_bytes += size
        encoded_bytes += 48 + size
        for allocation in allocations:
            # The observer normalizes both disk forms into one 256-bit integer.
            # A prefix of set bits is encoded in 8 bytes; sparse maps add 32.
            valid = allocation[1]
            encoded_bytes += 8 if valid & (valid + 1) == 0 else 40
    canonical = json.dumps(nodes, sort_keys=True, separators=(',', ':')).encode()
    bitmap_bytes = ((snapshot['info']['unit_count'] + 63) // 64) * 8
    return {'catalog': str(path.resolve()),
            'nodes_sha256': hashlib.sha256(canonical).hexdigest(),
            'nodes': len(nodes), 'extent_records': extents,
            'name_utf8_bytes': name_bytes,
            'encoded_full_catalog_bytes': encoded_bytes + 8,
            'replay_extent_capacity_model_bytes': extent_capacity * 40 + bitmap_bytes,
            'extent_capacity_model': 'libstdc++ doubling vector<Allocation>, sizeof(Allocation)=40; includes used bitmap; excludes inode/map/string/allocator overhead',
            'allocated_storage_bytes': snapshot['allocated_bytes'],
            'namespaces': namespaces}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('catalog', type=Path, nargs='+')
    args = parser.parse_args()
    print(json.dumps([summarize(path) for path in args.catalog], indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
