#!/usr/bin/env python3
"""Build changed common driver, keeping the qualified reachable engine libraries."""
import fcntl
import json
import pathlib
import shutil
import sys
import build_phases as build
import transition_campaign as base

PREVIOUS = pathlib.Path('/home/ubuntu/axiom-burst-phases.20260925.lqc1bp_g/runs/splinter-lqc1bp-g')
NATIVE = pathlib.Path('/mnt/nvme1/axiom-reachable-build.qrjchjrz/build')
PROOF = pathlib.Path('/home/ubuntu/axiom-reachable-mixed-5b.20260925.dm_94u80')


def main(root):
    base.completed(PREVIOUS)
    build.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build.no_measurement()
        proof = json.loads((PROOF / 'qualified-result.json').read_text())
        assert proof['state'] == 'PASS' and proof['build'] == str(NATIVE)
        assert build.digest(NATIVE / 'ycsb') == proof['binary_sha256']
        build.OLD_BUILD = NATIVE
        build.build(root)
        # The reusable build helper's old campaign labels do not identify the
        # new native libraries. Correct only this NEW, not-yet-frozen manifest.
        provenance = json.loads((root / 'native-provenance.json').read_text())
        provenance.update(axiom_qualified_campaign=str(PROOF),
                          axiom_qualified_binary_sha256=proof['binary_sha256'])
        (root / 'native-provenance.json').write_text(json.dumps(provenance, indent=2) + '\n')
        shutil.copy2(__file__, root / 'build_locality.py')
        shutil.copy2(PROOF / 'qualified-result.json', root / 'native-qualification.json')


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]).resolve())
