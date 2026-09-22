#!/usr/bin/env python3
"""Pure native pilot/scored command planning; never opens or launches a database.

Memory sizes are explicit candidates, not accepted total-RSS tiers. Execution
still requires the separate build, correctness, storage and exclusion gates.
"""
import pathlib

from validate_native import check_plan

MIX = {
    "A": ("0.5", "0.5", "0", "0", "0"),
    "B": ("0.95", "0.05", "0", "0", "0"),
    "C": ("1", "0", "0", "0", "0"),
    "D": ("0.95", "0", "0.05", "0", "0"),
    "E": ("0", "0", "0.05", "0.95", "0"),
    "F": ("0.5", "0", "0", "0", "0.5"),
}
WT_CONNECTION = (
    "session_max=256,log=(enabled=true,remove=true,file_max=64MB),"
    # Calibration candidate: the TurtleKV evaluation disables periodic WT
    # checkpoints. Keep WAL/commit-sync unchanged; account for retained logs
    # and checkpoint-on-close rather than claiming that deferred work vanished.
    "transaction_sync=(enabled=false),checkpoint=(wait=0),"
    "eviction=(threads_min=2,threads_max=4),mmap=false,use_environment=false,config_base=false"
    # Native documented policy candidate: retain more dirty/update data within
    # the SAME cache ceiling. The initial frozen pilot used native5/20 defaults.
    ",eviction_dirty_target=50,eviction_dirty_trigger=80,"
    "eviction_updates_target=25,eviction_updates_trigger=40"
)
WT_TABLE = (
    "key_format=u,value_format=u,allocation_size=4KB,block_compressor=none,"
    "lsm=(bloom_bit_count=16,bloom_hash_count=8,chunk_max=5GB,chunk_size=10MB),"
    "internal_page_max=4KB,leaf_key_max=0,leaf_value_max=0,leaf_page_max=32KB"
)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def positive(value, label):
    require(type(value) is int and value > 0, "positive integer required: " + label)
    return value


def make_plan(engine, workload, kind, records, transactions, database, memory, load_clients=None,
              wal_enabled=True):
    require(engine in ("wiredtiger", "leanstore"), "unknown engine")
    require(type(wal_enabled) is bool, "explicit boolean WAL policy required")
    require(wal_enabled or (engine == "wiredtiger" and kind == "calibration"),
            "WAL-disabled profile is a separate WT diagnostic, not the logged scored campaign")
    require(workload in MIX, "unknown workload")
    require(isinstance(database, str) and pathlib.PurePath(database).is_absolute()
            and not any(character in database for character in "\n\r\t\0")
            and ".." not in pathlib.PurePath(database).parts, "invalid database path")
    require(isinstance(memory, dict), "explicit memory configuration required")
    positive(records, "records")
    positive(transactions, "transactions")
    load = (16 if engine == "wiredtiger" else 96) if load_clients is None else load_clients
    require(type(load) is int and load in ((16, 96) if engine == "wiredtiger" else (96,)),
            "unsupported explicit native load-client profile")
    props = {
        "recordcount": str(records), "operationcount": str(transactions),
        "workload": "core", "loadthreadcount": str(load), "runthreadcount": "96",
        "readallfields": "true", "writeallfields": "true",
        "requestdistribution": "latest" if workload == "D" else "zipfian",
        "insertorder": "hashed", "keyencoding": "uint64be", "fieldcount": "1",
        "fieldlength": "120", "field_len_dist": "constant", "status": "true",
        "status.interval": "10", "measurementtype": "hdrhistogram",
        "minscanlength": "1", "maxscanlength": "100", "scanlengthdistribution": "uniform",
    }
    props.update(zip(("readproportion", "updateproportion", "insertproportion",
                      "scanproportion", "readmodifywriteproportion"), MIX[workload]))
    if engine == "wiredtiger":
        connection = WT_CONNECTION if wal_enabled else WT_CONNECTION.replace(
            "log=(enabled=true,", "log=(enabled=false,", 1)
        require(set(memory) == {"cache_mib"}, "unexpected WT memory setting")
        cache = positive(memory["cache_mib"], "cache_mib")
        # A numeric byte value avoids assuming whether a textual suffix is SI
        # or binary. Both the actual native configuration and plan record bytes.
        cache_bytes = cache * 1024**2
        props.update({
            "wiredtiger.home": database, "wiredtiger.format": "single",
            "wiredtiger.cache_size": str(cache_bytes), "wiredtiger.direct_io": "[data,log]",
            "wiredtiger.in_memory": "false", "wiredtiger.lsm_mgr.merge": "true",
            "wiredtiger.lsm_mgr.max_workers": "4",
            "wiredtiger.blk_mgr.allocation_size": "4KB",
            "wiredtiger.blk_mgr.compressor": "none", "wiredtiger.blk_mgr.bloom_bit_count": "16",
            "wiredtiger.blk_mgr.bloom_hash_count": "8", "wiredtiger.blk_mgr.chunk_max": "5GB",
            "wiredtiger.blk_mgr.chunk_size": "10MB",
            "wiredtiger.blk_mgr.btree.internal_page_max": "4KB",
            "wiredtiger.blk_mgr.btree.leaf_key_max": "0",
            "wiredtiger.blk_mgr.btree.leaf_value_max": "0",
            "wiredtiger.blk_mgr.btree.leaf_page_max": "32KB",
            "wiredtiger.connection_config": connection,
        })
        expected = [
            f"db config: create,cache_size={cache_bytes},direct_io=[data,log],"
            "in_memory=false,lsm_manager=(merge=true,worker_thread_max=4)," + connection,
            "table config: " + WT_TABLE,
        ]
    else:
        names = ("buffer_gib", "virtual_gib", "wal_buffer_mib", "txn_queue_mib",
                 "metadata_bytes_per_data_page")
        require(set(memory) == set(names), "incomplete/unexpected native memory configuration")
        for name in names:
            positive(memory[name], name)
        require(memory["virtual_gib"] >= memory["buffer_gib"], "virtual capacity below data pool")
        require(not any(character.isspace() for character in database),
                "native machine-readable path cannot contain whitespace")
        props.update({"leanstore.db_path": database, "leanstore.recover": "false"})
        for name in names[:-1]:
            props["leanstore." + name] = str(memory[name])
        expected = [
            "LEANSTORE_CONFIG workers=96"
            f" physical_gib={memory['buffer_gib']} virtual_gib={memory['virtual_gib']}"
            f" wal_buffer_mib={memory['wal_buffer_mib']} txn_queue_mib={memory['txn_queue_mib']}"
            f" metadata_bytes_per_data_page={memory['metadata_bytes_per_data_page']}"
            " wal=enabled wal_fsync=false direct_io=true page_bytes=4096"
            " client_dispatch=direct uring_single_issuer=false"
            " idle_slot_maintenance_ms=10"
            " commit=autonomous wal_variant=vector isolation=ru recover=0 path=" + database,
        ]
    plan = dict(engine=engine, workload=workload, kind=kind, records=records,
                wal_enabled=wal_enabled, durability_profile=("LOGGED_ASYNC_COMMIT" if wal_enabled
                    else "WAL_DISABLED_CHECKPOINT_ONLY"),
                transactions=transactions, load_clients=load, run_clients=96,
                expected_config_lines=expected, properties=props,
                database=database, memory=dict(memory),
                memory_calibration="NOT_ESTABLISHED_BY_PLAN")
    check_plan(plan)
    return plan


def arguments(plan, binary):
    """No shell parsing or override flags; each property becomes exactly one argv."""
    check_plan(plan)
    rebuilt = make_plan(plan["engine"], plan["workload"], plan["kind"],
                        plan["records"], plan["transactions"], plan["database"], plan["memory"],
                        plan["load_clients"], plan["wal_enabled"])
    require(plan == rebuilt, "plan changed after generation")
    require(isinstance(binary, str) and pathlib.PurePath(binary).is_absolute(),
            "absolute binary path required")
    args = [binary, "-db", plan["engine"], "-threads", "96"]
    for name, value in plan["properties"].items():
        args.extend(("-p", name + "=" + value))
    return args + ["-s", "-load", "-run"]
