#!/usr/bin/env python3
"""The historical source overlay must add only the qualified pre-open guard."""

from pathlib import Path
from types import SimpleNamespace
import unittest

import bisect_ycsb_rss_verified as endpoint


class PreopenOverlayTest(unittest.TestCase):
    def fixture(self, mount=True):
        return ('void AxiomDB::Init() {\n'
                '  std::ostringstream config_line;\n'
                '  config_line << "AXIOM_CONFIG example=1\\n";\n' + endpoint.ANCHOR +
                ('  pool_mount_ = std::make_unique<axiom::storage::Mount>(c.data_directory, c.storage);\n' if mount else '') +
                '  db_ = std::make_unique<axiom::Database>(c);\n'
                '}\nvoid AxiomDB::Cleanup() {\n  OriginalShutdownBehavior();\n}\n')

    def test_inserts_only_exact_guard_before_mount_or_direct_open(self):
        for mount in (True, False):
            with self.subTest(mount=mount):
                original = self.fixture(mount)
                updated = endpoint.add_preopen_guard(original)
                self.assertEqual(updated, original.replace(endpoint.ANCHOR, endpoint.GUARD + endpoint.ANCHOR))
                self.assertLess(updated.index(endpoint.GUARD), updated.index('db_ ='))

    def test_existing_qualified_guard_is_unchanged(self):
        guarded = endpoint.add_preopen_guard(self.fixture())
        self.assertEqual(endpoint.add_preopen_guard(guarded), guarded)

    def test_rejects_ambiguous_emission_and_unknown_existing_guard(self):
        for text in (self.fixture().replace(endpoint.ANCHOR, endpoint.ANCHOR * 2),
                     self.fixture().replace(endpoint.ANCHOR, '  // axiom.expected_configuration\n' + endpoint.ANCHOR)):
            with self.subTest(text=text), self.assertRaises(ValueError):
                endpoint.add_preopen_guard(text)

    def test_rejects_mount_before_guard(self):
        text = self.fixture(False).replace(endpoint.ANCHOR,
            '  pool_mount_ = std::make_unique<axiom::storage::Mount>(c.data_directory, c.storage);\n' + endpoint.ANCHOR)
        with self.assertRaisesRegex(ValueError, 'pool mount'):
            endpoint.add_preopen_guard(text)

    def test_rejects_open_before_guard(self):
        text = self.fixture(False).replace(endpoint.ANCHOR, '').replace(
            '  db_ = std::make_unique<axiom::Database>(c);\n',
            '  db_ = std::make_unique<axiom::Database>(c);\n' + endpoint.ANCHOR)
        with self.assertRaisesRegex(ValueError, 'database creation'):
            endpoint.add_preopen_guard(text)


class EndpointCommandTest(unittest.TestCase):
    def commands(self, **changes):
        values = dict(reference_build=Path('/reference'), cmake_args_file=Path('/args'),
                      namespace_helper_source=None, formatter_manifest=None,
                      jobs=32, lock=Path('/lock'), baseline_plan=Path('/baseline/plan.json'),
                      namespace='axiom-test', unit='test.service', support_root=Path('/support'),
                      diagnostic_load_records=200_000_000)
        values.update(changes)
        return endpoint.endpoint_commands(SimpleNamespace(**values), Path('/endpoint'),
                                          Path('/endpoint/src'), Path('/tools'))

    def test_defaults_to_fresh_formatter_without_namespace_helper(self):
        build, run = self.commands()
        self.assertNotIn('--namespace-helper-source', build)
        self.assertEqual(run[run.index('--formatter-manifest') + 1],
                         Path('/endpoint/build/formatter-manifest.json'))

    def test_external_formatter_and_optional_legacy_helper_are_forwarded(self):
        build, run = self.commands(formatter_manifest=Path('/qualified/formatter.json'),
                                   namespace_helper_source=Path('/optional/helper.cpp'))
        self.assertEqual(run[run.index('--formatter-manifest') + 1], Path('/qualified/formatter.json'))
        self.assertEqual(build[build.index('--namespace-helper-source') + 1], Path('/optional/helper.cpp'))


if __name__ == '__main__':
    unittest.main()
