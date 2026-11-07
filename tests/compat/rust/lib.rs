#![allow(non_camel_case_types, unused_imports, suspicious_double_ref_op)]
// Dependency-free ABI scaffold; the included upstream test body is unchanged.
extern crate self as libc;
pub type c_char = std::os::raw::c_char;
pub type c_void = std::ffi::c_void;
pub type size_t = usize;
#[repr(C)] pub struct rocksdb_t { _private: [u8; 0] }
#[repr(C)] pub struct rocksdb_options_t { _private: [u8; 0] }
#[repr(C)] pub struct rocksdb_writeoptions_t { _private: [u8; 0] }
#[repr(C)] pub struct rocksdb_readoptions_t { _private: [u8; 0] }
extern "C" {
    pub fn free(ptr: *mut c_void);
    #[link_name = "axiom_test_rocksdb_options_create"]
    pub fn rocksdb_options_create() -> *mut rocksdb_options_t;
    pub fn rocksdb_options_increase_parallelism(options: *mut rocksdb_options_t, threads: i32);
    pub fn rocksdb_options_optimize_level_style_compaction(options: *mut rocksdb_options_t, budget: u64);
    pub fn rocksdb_options_set_create_if_missing(options: *mut rocksdb_options_t, value: u8);
    pub fn rocksdb_open(options: *const rocksdb_options_t, name: *const c_char, error: *mut *mut c_char) -> *mut rocksdb_t;
    pub fn rocksdb_writeoptions_create() -> *mut rocksdb_writeoptions_t;
    pub fn rocksdb_writeoptions_destroy(options: *mut rocksdb_writeoptions_t);
    pub fn rocksdb_readoptions_create() -> *mut rocksdb_readoptions_t;
    pub fn rocksdb_readoptions_destroy(options: *mut rocksdb_readoptions_t);
    pub fn rocksdb_put(db: *mut rocksdb_t, options: *const rocksdb_writeoptions_t, key: *const c_char, key_size: size_t, value: *const c_char, value_size: size_t, error: *mut *mut c_char);
    #[link_name = "axiom_test_rocksdb_get"]
    pub fn rocksdb_get(db: *mut rocksdb_t, options: *const rocksdb_readoptions_t, key: *const c_char, key_size: size_t, value_size: *mut size_t, error: *mut *mut c_char) -> *mut c_char;
    pub fn rocksdb_close(db: *mut rocksdb_t);
    pub fn rocksdb_destroy_db(options: *const rocksdb_options_t, name: *const c_char, error: *mut *mut c_char);
}
mod upstream { include!("upstream_internal.rs"); }
