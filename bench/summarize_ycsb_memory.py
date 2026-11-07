#!/usr/bin/env python3
"""Read YCSB memory observations while retaining their distinct capture scopes."""
import argparse
import json
from pathlib import Path
import re


SCOPES = {
    'axiom-rss-peak': ('maximum RSS observed by the routing sampler before Shutdown; '
                       'printed at foreground-end; capture timestamp is not recorded'),
    'axiom-memory': 'memtable pipeline accounting after Shutdown; not a malloc or RSS snapshot',
    'axiom-storage': 'pool storage accounting at the phase named in the record',
    'axiom-governor-settle': 'governor state reported after storage shutdown',
}


def summarize(path):
    path = Path(path)
    result = {tag: [] for tag in SCOPES}
    with path.open() as stream:
        for number, line in enumerate(stream, 1):
            match = re.match(r'^\[([^]]+)\]\s+(.*)$', line)
            if not match or match[1] not in SCOPES:
                continue
            tag = match[1]
            result[tag].append({
                'line': number, 'scope': SCOPES[tag],
                'capture_timestamp': None,
                'fields': dict(re.findall(r'(\w+)=([^\s]+)', match[2]))})
    if not result['axiom-rss-peak']:
        raise ValueError(f'no sampled RSS allocation snapshot: {path}')
    return {'log': str(path.resolve()), 'records': result,
            'units': 'field names ending _kib are KiB; malloc and extent bytes are bytes',
            'claim_limit': ('Do not merge records across tags or call the sampled RSS peak '
                            'the process high-water mark or a final allocation snapshot.')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path, nargs='+')
    args = parser.parse_args()
    print(json.dumps([summarize(path) for path in args.log], indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
