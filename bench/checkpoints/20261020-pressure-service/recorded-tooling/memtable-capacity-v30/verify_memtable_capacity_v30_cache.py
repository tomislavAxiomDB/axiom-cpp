#!/usr/bin/env python3
"""Read-only elastic-cache accounting gates for the representative 5B run."""
import csv
import json
import pathlib
import re
import sys
import unittest

PIPELINE = 716308480
SLAB = 1060864


def require(ok, message):
    if not ok:
        raise ValueError(message)


def fields(line):
    return dict(re.findall(r"([A-Za-z0-9_]+)=([^\s]+)", line))


def check_foreground(cache, limit=PIPELINE):
    for key in ("floor_bytes", "elastic_bytes", "elastic_peak_bytes",
                "elastic_control_bytes", "elastic_grows", "elastic_shrinks",
                "slots", "resident", "hits", "misses", "budget_mb"):
        require(cache.get(key, "").isdigit(), "missing cache counter: " + key)
    c = {key: int(value) for key, value in cache.items() if value.isdigit()}
    require(c["floor_bytes"] == 65536, "protected cache floor")
    require(0 <= c["elastic_bytes"] <= c["elastic_peak_bytes"] <= limit,
            "cache loan/peak bound")
    require(c["elastic_bytes"] % SLAB == 0 and c["elastic_peak_bytes"] % SLAB == 0,
            "charged slab granularity")
    require(c["elastic_control_bytes"] == 9336, "qualified fixed control bytes")
    require(c["slots"] == 16 + c["elastic_bytes"] // SLAB * 256,
            "slots vs charged slabs")
    require(0 <= c["resident"] <= c["slots"], "cache residents")
    require(c["budget_mb"] == (65536 + c["elastic_bytes"]) // 2**20,
            "reported cache budget")
    require(c["elastic_grows"] >= c["elastic_shrinks"] and
            (c["elastic_grows"] - c["elastic_shrinks"]) * SLAB == c["elastic_bytes"],
            "cache growth/shrink accounting")


def check_samples(rows, limit=PIPELINE):
    n = peak = joint_peak = reclaims = reclaim_ns = peak_counter = 0
    for row in rows:
        require(None not in row, "ragged memory sample")
        loan = int(row["cache_pipeline_reserved_now"])
        mem = int(row["memtable_reserved_now"])
        reported_peak = int(row["cache_pipeline_reserved_peak"])
        require(int(row["memtable_reservation_limit"]) == limit, "pipeline limit changed")
        require(0 <= loan <= reported_peak <= limit and mem >= 0 and mem + loan <= limit,
                "joint memtable/cache bound")
        require(loan % SLAB == 0 and reported_peak % SLAB == 0, "sample slab charge")
        fold = int(row["compaction_workspace_reserved_now"])
        fold_limit = int(row["compaction_workspace_limit"])
        require(0 <= fold <= fold_limit and
                mem + loan + fold <= int(row["resident_pipeline_limit"]),
                "separate fold / total resident budget")
        new_reclaims = int(row["cache_pipeline_reclaims"])
        new_ns = int(row["cache_pipeline_reclaim_ns"])
        require(new_reclaims >= reclaims and new_ns >= reclaim_ns and
                reported_peak >= peak_counter, "nonmonotonic cache telemetry")
        reclaims, reclaim_ns, peak_counter = new_reclaims, new_ns, reported_peak
        peak, joint_peak = max(peak, loan), max(joint_peak, mem + loan)
        n += 1
    require(n > 2, "insufficient memory samples")
    require(loan == 0 and mem == 0 and fold == 0, "terminal reservations not drained")
    return dict(samples=n, sampled_peak_loan_bytes=peak,
                charged_peak_loan_bytes=peak_counter, sampled_joint_peak_bytes=joint_peak,
                write_reclaims=reclaims, write_reclaim_ns=reclaim_ns,
                terminal_cache_bytes=loan, terminal_memtable_bytes=mem)


def verify(root):
    text = (root / "run.log").read_text()
    require(not re.search(r"maintenance stopped|FATAL:|terminate called|Assertion .*failed|Segmentation fault", text),
            "fatal diagnostic")
    configs = re.findall(r"^\[config\] page_cache_share_pipeline=1 .+$", text, re.M)
    require(len(configs) == 1 and fields(configs[0]).get("floor_bytes") == "65536",
            "explicit sharing configuration")
    lines = re.findall(r"^\[axiom-cache\] phase=foreground .+$", text, re.M)
    require(len(lines) == 1, "foreground cache telemetry")
    cache = fields(lines[0])
    check_foreground(cache)
    with (root / "memory-samples.tsv").open() as stream:
        samples = check_samples(csv.DictReader(stream, delimiter="\t"))
    require(int(cache["elastic_peak_bytes"]) <= samples["charged_peak_loan_bytes"],
            "peak charge missing from coherent memory samples")
    # Activation is a separate outcome, not an invented cache hit attribution.
    exercised = samples["charged_peak_loan_bytes"] > 0 and int(cache["elastic_grows"]) > 0
    return dict(validation="PASS", sharing_exercised=exercised,
                obligatory_floor_bytes=65536, pipeline_limit_bytes=PIPELINE,
                foreground=cache, **samples)


class Tests(unittest.TestCase):
    def test_foreground_and_mutations(self):
        c = dict(floor_bytes="65536", elastic_bytes=str(SLAB), elastic_peak_bytes=str(SLAB),
                 elastic_control_bytes="9336", elastic_grows="2", elastic_shrinks="1",
                 slots="272", resident="270", hits="100", misses="100", budget_mb="1")
        check_foreground(c)
        for key, bad in (("floor_bytes", "0"), ("slots", "16"), ("resident", "273"),
                         ("elastic_bytes", str(SLAB + 1)), ("elastic_peak_bytes", "0"),
                         ("elastic_shrinks", "0"), ("elastic_control_bytes", "0")):
            with self.assertRaises(ValueError):
                check_foreground(dict(c, **{key: bad}))

    def test_coherent_joint_bound_and_drain(self):
        row = dict(cache_pipeline_reserved_now=str(SLAB), cache_pipeline_reserved_peak=str(SLAB),
                   memtable_reserved_now=str(PIPELINE - SLAB), memtable_reservation_limit=str(PIPELINE),
                   compaction_workspace_reserved_now="0", compaction_workspace_limit="0",
                   resident_pipeline_limit=str(PIPELINE), cache_pipeline_reclaims="0",
                   cache_pipeline_reclaim_ns="0")
        end = dict(row, cache_pipeline_reserved_now="0", memtable_reserved_now="0")
        check_samples([row, row, end])
        for bad in (dict(row, memtable_reserved_now=str(PIPELINE)),
                    dict(row, cache_pipeline_reserved_peak="0"),
                    dict(row, compaction_workspace_reserved_now="1")):
            with self.assertRaises(ValueError):
                check_samples([row, bad, end])
        with self.assertRaises(ValueError):
            check_samples([row, row, row])


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        unittest.main(argv=[sys.argv[0]])
    else:
        print(json.dumps(verify(pathlib.Path(sys.argv[1])), indent=2))
