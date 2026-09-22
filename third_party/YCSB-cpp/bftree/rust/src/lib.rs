//! Thin C ABI over pinned Bf-Tree plus recorded scan and I/O-ring ownership fixes. No operation batching,
//! RPC workers, surrogate index, row cache, or recovery implementation.
use bf_tree::{BfTree, Config, LeafInsertResult, LeafReadResult, ScanReturnField,
              StorageBackend, WalConfig};
use std::{ffi::{c_char, c_void, CStr}, path::Path, slice, sync::Arc, time::Duration};

unsafe fn path<'a>(p: *const c_char) -> &'a Path {
    Path::new(CStr::from_ptr(p).to_str().expect("non-UTF8 Bf-Tree path"))
}

#[no_mangle]
pub unsafe extern "C" fn bft_open(p: *const c_char, buffer_bytes: usize,
    page_bytes: usize, wal_segment_bytes: usize, wal_flush_us: u64,
    wal_direct: u32, snapshot_support: u32, min_record_bytes: usize,
    max_record_bytes: usize, data_backend: u32, wal_enabled: u32) -> *mut BfTree {
    let file = path(p);
    assert!(!file.exists(), "refuse to overwrite a database");
    let wal_path = file.with_extension("wal");
    assert!(!wal_path.exists(), "refuse to overwrite a WAL");
    assert!(wal_segment_bytes >= 4096 && wal_segment_bytes % 4096 == 0);
    assert!(wal_direct <= 1, "invalid WAL backend selector");
    assert!(snapshot_support <= 1, "invalid snapshot support selector");
    assert!(wal_enabled <= 1, "invalid WAL enabled selector");
    let data_backend = match data_backend {
        0 => StorageBackend::StdDirect,
        1 => StorageBackend::IoUringBlocking,
        2 => StorageBackend::IoUringPolling,
        _ => panic!("invalid direct data backend selector"),
    };
    assert!((4..=142).contains(&min_record_bytes));
    assert!((142..=2048).contains(&max_record_bytes));
    let mut config = Config::new(file, buffer_bytes);
    config.storage_backend(data_backend)
        .leaf_page_size(page_bytes).cb_max_key_len(8)
        .cb_min_record_size(min_record_bytes).cb_max_record_size(max_record_bytes)
        .use_snapshot(snapshot_support == 1);
    if wal_enabled == 1 {
        // Native buffered WAL is independent of the always-direct data backend.
        // Keep native append-and-wait and no per-commit fsync semantics unchanged.
        let mut wal = WalConfig::new(wal_path);
        wal.storage_backend(if wal_direct == 1 { StorageBackend::StdDirect }
                            else { StorageBackend::Std })
            .segment_size(wal_segment_bytes)
            .flush_interval(Duration::from_micros(wal_flush_us));
        config.enable_write_ahead_log(Arc::new(wal));
    }
    // WAL-off is the upstream supported default, not a bypass of native waits.
    match BfTree::with_config(config, None) {
        Ok(tree) => Box::into_raw(Box::new(tree)),
        Err(error) => { eprintln!("BFTREE_OPEN_ERROR {error:?}"); std::ptr::null_mut() }
    }
}

#[no_mangle]
pub unsafe extern "C" fn bft_recover_snapshot(p: *const c_char) -> *mut BfTree {
    // Only the small correctness test uses this path. Upstream snapshot
    // recovery selects a buffered backend; it is not a scored-workload reopen.
    match BfTree::new_from_cpr_snapshot(path(p), false, None, None, None) {
        Ok(tree) => Box::into_raw(Box::new(tree)),
        Err(error) => { eprintln!("BFTREE_RECOVER_ERROR {error:?}"); std::ptr::null_mut() }
    }
}

#[no_mangle]
pub unsafe extern "C" fn bft_close(tree: *mut BfTree) { drop(Box::from_raw(tree)); }

#[no_mangle]
pub unsafe extern "C" fn bft_snapshot(tree: *const BfTree, p: *const c_char) {
    assert!(!path(p).exists(), "refuse to overwrite a snapshot");
    (*tree).cpr_snapshot(path(p));
}

#[no_mangle]
pub unsafe extern "C" fn bft_put(tree: *const BfTree, key: *const u8,
    key_len: usize, value: *const u8, value_len: usize) -> i32 {
    match (*tree).insert(slice::from_raw_parts(key, key_len), slice::from_raw_parts(value, value_len)) {
        LeafInsertResult::Success => 0,
        LeafInsertResult::InvalidKV(reason) => { eprintln!("BFTREE_PUT_ERROR {reason}"); 2 }
    }
}

#[no_mangle]
pub unsafe extern "C" fn bft_get(tree: *const BfTree, key: *const u8,
    key_len: usize, value: *mut u8, capacity: usize, length: *mut usize) -> i32 {
    *length = 0;
    match (*tree).read(slice::from_raw_parts(key, key_len), slice::from_raw_parts_mut(value, capacity)) {
        LeafReadResult::Found(n) => { *length = n as usize; 0 }
        LeafReadResult::Deleted | LeafReadResult::NotFound => 1,
        LeafReadResult::InvalidKey => 2,
    }
}

#[no_mangle]
pub unsafe extern "C" fn bft_delete(tree: *const BfTree, key: *const u8, key_len: usize) -> i32 {
    if key_len == 0 || key_len > 8 { return 2; }
    (*tree).delete(slice::from_raw_parts(key, key_len));
    0
}

type Callback = unsafe extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize) -> i32;

#[no_mangle]
pub unsafe extern "C" fn bft_scan(tree: *const BfTree, key: *const u8, key_len: usize,
    count: usize, context: *mut c_void, callback: Callback) -> i32 {
    if count == 0 { return 0; }
    let Ok(mut iter) = (*tree).scan_with_count(slice::from_raw_parts(key, key_len), count,
                                               ScanReturnField::KeyAndValue) else { return 2; };
    let mut record = [0u8; 4096];
    while let Some((key_len, value_len)) = iter.next(&mut record) {
        if callback(context, record.as_ptr(), key_len, record.as_ptr().add(key_len), value_len) != 0 {
            return 3;
        }
    }
    0
}
