#!/usr/bin/env python3
"""Synthetic direct-I/O gates; no engine execution, files or device I/O."""
import os
import stat
import unittest

from inspect_native_io import (PhaseProgress, fd_flags, parse_alignment,
                               validate_snapshot, within_database)

DB = "/mnt/nvme1/axiom-native-pilot.synthetic/database"
ALIGN = dict(mask=0x2000, dio_mem_align=4, dio_offset_align=512)


def row(path, access=os.O_RDWR, direct=True):
    return dict(path=path, mode=stat.S_IFREG | 0o600,
                flags=access | (os.O_DIRECT if direct else 0), size_bytes=4096,
                allocated_bytes=4096, alignment=dict(ALIGN))


def rows(engine):
    if engine == "wiredtiger":
        return [row(DB + "/ycsbc.wt"), row(DB + "/WiredTiger.wt"),
                row(DB + "/WiredTigerLog.0000000001"),
                row(DB + "/WiredTiger.lock", direct=False)]
    return [row(DB), row(DB, os.O_WRONLY), row(DB, os.O_RDONLY)]


class NativeIO(unittest.TestCase):
    def test_explicit_wal_disabled_keeps_data_bypass_and_rejects_wal(self):
        evidence = rows("wiredtiger")
        data_only = [row for row in evidence if "WiredTigerLog." not in row["path"]]
        result = validate_snapshot("wiredtiger", DB, data_only, "", wal_enabled=False)
        self.assertEqual(result["io_validation"], "PASS")
        self.assertFalse(result["wal_enabled"])
        with self.assertRaises(RuntimeError):
            validate_snapshot("wiredtiger", DB, evidence, "", wal_enabled=False)
        with self.assertRaises(RuntimeError):
            validate_snapshot("wiredtiger", DB, data_only, "")
        with self.assertRaises(RuntimeError):
            validate_snapshot("wiredtiger", DB, [], "", wal_enabled=False)
        data_only[0]["flags"] &= ~os.O_DIRECT
        with self.assertRaises(RuntimeError):
            validate_snapshot("wiredtiger", DB, data_only, "", wal_enabled=False)
        with self.assertRaises(RuntimeError):
            validate_snapshot("leanstore", DB, rows("leanstore"), "", wal_enabled=False)

    def test_both_native_profiles_and_small_controls(self):
        for engine in ("wiredtiger", "leanstore"):
            result = validate_snapshot(engine, DB, rows(engine), "anonymous mapping\n")
            self.assertEqual(result["io_validation"], "PASS")
            self.assertEqual(result["scope"], "DESCRIPTOR_SNAPSHOT_ONLY")
            self.assertEqual(len(result["bulk_descriptors"]), 3)
            self.assertEqual(len(result["control_descriptors"]), engine == "wiredtiger")

    def test_any_buffered_bulk_descriptor_rejected(self):
        for engine in ("wiredtiger", "leanstore"):
            for index in range(3):
                evidence = rows(engine)
                evidence[index]["flags"] &= ~os.O_DIRECT
                with self.subTest(engine=engine, index=index), self.assertRaises(RuntimeError):
                    validate_snapshot(engine, DB, evidence, "")

    def test_data_and_wal_both_required(self):
        for engine in ("wiredtiger", "leanstore"):
            with self.assertRaises(RuntimeError):
                validate_snapshot(engine, DB, [], "")
            for evidence in ([rows(engine)[0]], [rows(engine)[-2]]):
                with self.assertRaises(RuntimeError):
                    validate_snapshot(engine, DB, evidence, "")

    def test_mappings_and_deleted_mappings_rejected(self):
        for engine in ("wiredtiger", "leanstore"):
            path = rows(engine)[0]["path"]
            for suffix in ("", " (deleted)"):
                mapping = "1000-2000 rw-s 00000000 103:00 1 " + path + suffix
                with self.assertRaises(RuntimeError):
                    validate_snapshot(engine, DB, rows(engine), mapping)
            validate_snapshot(engine, DB, rows(engine),
                              "1000-2000 rw-p 00000000 00:00 0\n"
                              "2000-3000 r-xp 00000000 103:00 1 /outside/binary")

    def test_allocation_sizes_and_alignment(self):
        output = "\n".join("stat." + name + " = " + str(value) for name, value in ALIGN.items())
        self.assertEqual(parse_alignment(output), ALIGN)
        with self.assertRaises(RuntimeError):
            parse_alignment(output + "\nstat.mask = 0\n")
        for change in (dict(mask=0), dict(dio_mem_align=0), dict(dio_offset_align=0),
                       dict(dio_mem_align=8192), dict(dio_offset_align=3)):
            evidence = rows("leanstore")
            evidence[0]["alignment"].update(change)
            with self.assertRaises(RuntimeError):
                validate_snapshot("leanstore", DB, evidence, "")

    def test_preallocation_is_not_populated_table_evidence(self):
        evidence = rows("wiredtiger") + [dict(row(DB + "/WiredTigerPreplog.0000000002"), size_bytes=0)]
        validate_snapshot("wiredtiger", DB, evidence, "")
        with self.assertRaises(RuntimeError):
            validate_snapshot("wiredtiger", DB, evidence[1:], "")
        evidence[-1]["flags"] &= ~os.O_DIRECT
        with self.assertRaises(RuntimeError):
            validate_snapshot("wiredtiger", DB, evidence, "")
        for size in (0, 4097):
            evidence = rows("leanstore")
            evidence[0]["size_bytes"] = size
            with self.assertRaises(RuntimeError):
                validate_snapshot("leanstore", DB, evidence, "")

    def test_control_files_are_bounded_and_paths_exact(self):
        for path, size in ((DB + "/unknown", 4096), (DB + "/WiredTiger.turtle", 2 * 1024**2)):
            evidence = rows("wiredtiger") + [dict(row(path, direct=False), size_bytes=size)]
            with self.assertRaises(RuntimeError):
                validate_snapshot("wiredtiger", DB, evidence, "")
        self.assertFalse(within_database("wiredtiger", DB, DB + "-other/ycsbc.wt"))
        self.assertFalse(within_database("leanstore", DB, DB + "/unexpected"))
        self.assertTrue(within_database("leanstore", DB, DB + " (deleted)"))

    def test_kernel_flags_are_octal_not_printed_config(self):
        self.assertEqual(fd_flags("pos:\t0\nflags:\t0140002\nmnt_id:\t1\n") & os.O_DIRECT, os.O_DIRECT)
        for text in ("direct_io=true", "flags: 0x4000", "flags: 40000\nflags: 0\n"):
            with self.assertRaises(RuntimeError):
                fd_flags(text)

    def test_phase_progress_is_positive_complete_and_current(self):
        reader = PhaseProgress()
        self.assertIsNone(reader.feed("Load threads: 16\n0 sec: 0 operations;\n"))
        self.assertIsNone(reader.feed("10 sec: 123 operations;"))
        self.assertEqual(reader.feed(" [INSERT: Count=123]\n"), "load")
        self.assertIsNone(reader.feed("20 sec: 200 operations;\nLoad runtime(sec): 20\nRun threads: 96\n"))
        self.assertEqual(reader.feed("10 sec: 150 operations; [READ: Count=100] [UPDATE: Count=50]\n"), "run")
        self.assertIsNone(reader.feed("11 sec: 160 operations;\nRun runtime(sec): 11\n"))


if __name__ == "__main__":
    unittest.main()
