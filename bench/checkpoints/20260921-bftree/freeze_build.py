#!/usr/bin/env python3
"""Persist the exact native patch, binaries, adapter, hashes and rebuild inputs."""
import hashlib
import argparse
import json
import pathlib
import shutil
import subprocess

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BUILD = pathlib.Path('/mnt/nvme1/axiom-bftree-build.jFlyw8dI')
PREP = pathlib.Path('/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ')


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main(label):
    assert label and all(c.isalnum() or c in '-_' for c in label), 'invalid packet label'
    native = BUILD / 'bf-tree'
    revision = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=native, text=True).strip()
    assert revision == 'ca6130715eeba872682747852b5da2cde32838aa'
    changed = subprocess.check_output(['git', 'diff', '--name-only', 'HEAD'], cwd=native, text=True).splitlines()
    assert changed == ['src/circular_buffer/mod.rs', 'src/config.rs', 'src/fs/io_uring_vfs.rs',
                       'src/range_scan.rs', 'src/tests/concurrent.rs', 'src/tree.rs'], changed
    patches = [REPO / 'third_party/YCSB-cpp/bftree/patches' / name for name in
               ('0001-scan-clean-mini-base.patch', '0002-thread-local-io-rings.patch',
                '0003-aligned-buffer-capacity.patch')]
    for patch in patches:
        subprocess.run(['git', 'apply', '--reverse', '--check', str(patch)], cwd=native, check=True)
    output = PREP / label
    output.mkdir(exist_ok=False)
    for src, name in ((BUILD / 'cpp-build/frozen-harness/ycsb', 'ycsb'),
                      (BUILD / 'cpp-build/test_bftree_runtime', 'test_bftree_runtime'),
                      (PREP / 'bf-tree-ca613071.tar.gz', 'upstream-source.tar.gz')):
        shutil.copy2(src, output / name)
    for patch in patches:
        shutil.copy2(patch, output / patch.name)
    subprocess.run(['tar', '-czf', str(output / 'adapter-source.tar.gz'), '-C', str(REPO),
                    'third_party/YCSB-cpp/bftree', 'bench/checkpoints/20260921-bftree'], check=True)
    with (output / 'actual-native.diff').open('x') as stream:
        subprocess.run(['git', 'diff', '--binary', 'HEAD'], cwd=native, stdout=stream, check=True)
    with (output / 'native-configured.txt').open('x') as stream:
        subprocess.run(['cmake', '-LA', '-N', str(BUILD / 'cpp-build')], stdout=stream, check=True)
    manifest = dict(upstream_commit=revision, patches=[p.name for p in patches],
        rustc='1.98.1 (48a229cea 2026-09-01)', profile='release opt-level=3 debug=1 panic=abort',
        native_backends=['StdDirect', 'IoUringBlocking', 'IoUringPolling'], default_native_backend='StdDirect',
        wal_backends=['Std', 'StdDirect'], default_wal_backend='Std',
        wal_enabled_supported=[True, False], default_wal_enabled=True,
        preallocation='optional_linux_fallocate_after_native_open_before_client_publication',
        default_preallocate_bytes=0,
        buffer_capacity='exact_bytes_at_least_1MiB_aligned_to_4096_no_power_of_two_requirement',
        buffer_wrapping='power_of_two_mask_otherwise_modulo',
        leaf_page_bytes_supported=[16384, 32768], default_leaf_page_bytes=16384,
        snapshot_on_close_supported=[True, False], default_snapshot_on_close=True,
        native_snapshot_support='enabled_exactly_when_snapshot_on_close_is_true',
        native_record_size_bounds='supported_properties_min_record_bytes_max_record_bytes',
        default_min_record_bytes=4, default_max_record_bytes=2048,
        standard_logical_pair_bytes=142, standard_field_payload_bytes=120,
        explicit_diagnostic_pair_bytes=32, explicit_diagnostic_field_payload_bytes=10,
        diagnostic_key_value_split=[8, 24], diagnostic_is_scored=False,
        cargo_manifest='third_party/YCSB-cpp/bftree/rust/Cargo.toml',
        cargo_config='patch."https://github.com/microsoft/bf-tree".bf-tree.path="<patched-native-source>"',
        frozen_harness='/home/ubuntu/axiom-splinter-96-bf-5b.20260920.hvwwdtwt/provenance/frozen-source.tar.gz',
        frozen_harness_sha256='81afa865e4197d51d8e00a5ecebb9e3b3a063509e50820bd87c6356b0fb0f9f9',
        artifacts={p.name: sha(p) for p in sorted(output.iterdir())})
    with (output / 'build.json').open('x') as stream:
        json.dump(manifest, stream, indent=2)
        stream.write('\n')
    with (output / 'build.sha256').open('x') as stream:
        stream.write(''.join(sha(p) + '  ' + p.name + '\n' for p in sorted(output.iterdir())
                             if p.name != 'build.sha256'))
    print(output)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('label', nargs='?', default='build-scan-clean-mini-base')
    main(parser.parse_args().label)
