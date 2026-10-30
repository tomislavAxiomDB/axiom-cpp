"""The live reader and archived JSON must compare without masking data changes."""
import copy
import json
import unittest

from run_representative import catalog_nodes


class CatalogBoundary(unittest.TestCase):
    def setUp(self):
        self.live = [{'name': b'owned/one.sst', 'revision': 3, 'id': 7,
                      'size': 4096, 'directory': False, 'allocations': [(9, 3), (10, 7)]}]
        self.archived = json.loads('''{"owned/one.sst": {"id": 7, "size": 4096,
            "directory": false, "allocations": [[9, 3], [10, 7]]}}''')

    def test_live_reader_matches_archived_representation(self):
        self.assertEqual(catalog_nodes(self.live), self.archived)
        self.assertEqual(json.loads(json.dumps(catalog_nodes(self.live))), self.archived)

    def test_retained_identity_size_and_allocation_changes_are_rejected(self):
        for key, value in [('id', 8), ('size', 8192), ('directory', True),
                           ('allocations', [(9, 1), (10, 7)])]:
            with self.subTest(key=key):
                changed = copy.deepcopy(self.live)
                changed[0][key] = value
                self.assertNotEqual(catalog_nodes(changed), self.archived)
        self.assertNotEqual(catalog_nodes([]), self.archived)


if __name__ == '__main__':
    unittest.main()
