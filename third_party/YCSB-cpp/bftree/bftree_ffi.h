#ifndef YCSB_BFTREE_FFI_H_
#define YCSB_BFTREE_FFI_H_
#include <cstddef>
#include <cstdint>

extern "C" {
struct BftHandle;
// Native panics abort rather than unwinding through C++. No failed operation
// is silently converted into success. Handles outlive every client call.
BftHandle* bft_open(const char* path, size_t buffer_bytes, size_t page_bytes,
                    size_t wal_segment_bytes, uint64_t wal_flush_us, uint32_t wal_direct,
                    uint32_t snapshot_support, size_t min_record_bytes, size_t max_record_bytes,
                    uint32_t data_backend, uint32_t wal_enabled);
BftHandle* bft_recover_snapshot(const char* path);
void bft_close(BftHandle*);
void bft_snapshot(const BftHandle*, const char* path);
int bft_put(const BftHandle*, const uint8_t* key, size_t key_len,
            const uint8_t* value, size_t value_len);
int bft_get(const BftHandle*, const uint8_t* key, size_t key_len,
            uint8_t* value, size_t capacity, size_t* length);
int bft_delete(const BftHandle*, const uint8_t* key, size_t key_len);
typedef int (*BftScanCallback)(void*, const uint8_t*, size_t, const uint8_t*, size_t);
int bft_scan(const BftHandle*, const uint8_t* key, size_t key_len, size_t count,
             void* context, BftScanCallback callback);
}
#endif
