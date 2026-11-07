#!/usr/bin/env python3
"""Regression checks for stale allocator linkage and sealed-binary tampering."""

import json
from pathlib import Path
import tempfile
import unittest

import build_ycsb_verified as builder
import raw_pool_lifecycle


class BuildProvenanceTest(unittest.TestCase):
    def test_rejects_old_allocator_even_with_fresh_core(self):
        build = Path('/new/build')
        with self.assertRaisesRegex(ValueError, 'librinne_rt.a'):
            builder.verify_archive_paths([
                '/new/build/axiom-build/libaxiom_core.a',
                '/old/build/axiom-build/lib/rinne/librinne_rt.a',
            ], build)

    def test_rejects_missing_or_duplicate_allocator(self):
        core = 'axiom-build/libaxiom_core.a'
        runtime = 'axiom-build/lib/rinne/librinne_rt.a'
        for inputs in ([core], [core, runtime, runtime]):
            with self.subTest(inputs=inputs), self.assertRaises(ValueError):
                builder.verify_archive_paths(inputs, Path('/new/build'))

    def test_accepts_relative_paths_from_same_fresh_build(self):
        paths = builder.verify_archive_paths([
            'axiom-build/libaxiom_core.a', 'axiom-build/lib/rinne/librinne_rt.a'
        ], Path('/new/build'))
        self.assertEqual(paths['librinne_rt.a'], Path('/new/build/axiom-build/lib/rinne/librinne_rt.a'))

    def test_formatter_links_resolve_from_its_own_working_directory(self):
        build = Path('/new/build')
        builder.verify_archive_paths(['libaxiom_core.a', 'lib/rinne/librinne_rt.a'],
                                     build, build / 'axiom-build')
        with self.assertRaisesRegex(ValueError, 'libaxiom_core.a'):
            builder.verify_archive_paths(['libaxiom_core.a', 'lib/rinne/librinne_rt.a'],
                                         build, Path('/old/build/axiom-build'))

    def test_emitted_formatter_verifies_parent_and_rejects_binary_tampering(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            formatter_source = source / 'tools/storage_admin.cpp'
            formatter_source.parent.mkdir(parents=True)
            formatter_source.write_text('formatter source')
            def artifact(path, data):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
                return {'path': str(path), 'sha256': builder.digest(path)}
            binary = artifact(root / 'bin/axiom-storage', b'formatter')
            core = artifact(root / 'cmake/axiom-build/libaxiom_core.a', b'core')
            runtime = artifact(root / 'cmake/axiom-build/lib/rinne/librinne_rt.a', b'runtime')
            source_item = {'path': str(formatter_source), 'sha256': builder.digest(formatter_source)}
            source_manifest = root / 'source-manifest.json'
            builder.write_json(source_manifest, builder.snapshot(source))
            manifest = {
                'schema': 1, 'state': 'PASS', 'source_directory': str(source),
                'source_manifest': str(source_manifest), 'build_directory': str(root / 'cmake'),
                'link_argv': [core['path'], runtime['path']],
                'artifacts': {'binary:axiom-storage': binary, 'core': core,
                              'runtime': runtime, 'formatter-source': source_item},
                'binaries': {'axiom-storage': binary},
                'formatter': {'binary': binary, 'source': source_item, 'inputs': [core, runtime],
                              'argv': ['c++', 'libaxiom_core.a', 'lib/rinne/librinne_rt.a'],
                              'cwd': str(root / 'cmake/axiom-build')}}
            parent = root / 'build-manifest.json'
            builder.write_json(parent, manifest)
            parent_hash = builder.digest(parent)
            emitted = builder.emit_formatter_manifest(root)
            self.assertEqual(emitted['parent_build_manifest']['sha256'], parent_hash)
            self.assertEqual(builder.digest(parent), parent_hash)
            self.assertEqual(raw_pool_lifecycle.verify_formatter(root / 'formatter-manifest.json')['state'], 'PASS')
            Path(binary['path']).write_bytes(b'tampered formatter')
            with self.assertRaisesRegex(ValueError, 'artifact changed'):
                raw_pool_lifecycle.verify_formatter(root / 'formatter-manifest.json')

    def test_verify_rejects_modified_binary_and_source(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            source.mkdir()
            source_file = source / 'engine.cc'
            source_file.write_text('original source')
            binary = root / 'ycsb'
            binary.write_bytes(b'original executable')
            source_manifest = root / 'source-manifest.json'
            builder.write_json(source_manifest, builder.snapshot(source))
            artifact = {'path': str(binary), 'sha256': builder.digest(binary)}
            archives = {}
            for name in ('axiom-build/libaxiom_core.a', 'axiom-build/lib/rinne/librinne_rt.a'):
                path = root / 'cmake' / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'fresh archive')
                archives[name] = {'path': str(path), 'sha256': builder.digest(path)}
            manifest = {
                'schema': 1, 'state': 'PASS', 'source_directory': str(source),
                'source_manifest': str(source_manifest), 'build_directory': str(root / 'cmake'),
                'link_argv': ['axiom-build/libaxiom_core.a', 'axiom-build/lib/rinne/librinne_rt.a'],
                'artifacts': {'binary:ycsb': artifact, **archives}, 'binaries': {'ycsb': artifact},
            }
            builder.write_json(root / 'build-manifest.json', manifest)
            self.assertEqual(builder.verify(root)['state'], 'PASS')
            binary.write_bytes(b'stale executable')
            with self.assertRaisesRegex(ValueError, 'artifact changed'):
                builder.verify(root)
            binary.write_bytes(b'original executable')
            source_file.write_text('changed source')
            with self.assertRaisesRegex(ValueError, 'source changed'):
                builder.verify(root)

    def test_verify_rejects_incomplete_build(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / 'build-manifest.json').write_text(json.dumps({'schema': 1, 'state': 'BUILDING'}))
            with self.assertRaisesRegex(ValueError, 'completed verified manifest'):
                builder.verify(root)


if __name__ == '__main__':
    unittest.main()
