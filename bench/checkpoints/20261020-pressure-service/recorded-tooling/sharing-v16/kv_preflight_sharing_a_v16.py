#!/usr/bin/env python3
from pathlib import Path
import json
import sys
import sharing_v16_common as common
def check(binary, packet, properties=common.R / 'kv/storage_pool_ycsb.properties'):
    return common.preflight('a', binary, packet, properties)
if __name__ == '__main__':
    print(json.dumps(check(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()), indent=2))
