#ifndef RINNE_RT_H
#define RINNE_RT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

void rinne_rt_init(void);
void rinne_rt_shutdown(void);

uint64_t rinne_halloc(size_t size);
void     rinne_hfree(uint64_t handle);
uint64_t rinne_hrealloc(uint64_t handle, size_t new_size);

size_t rinne_block_size(uint64_t handle);
void   rinne_trim(void);

void*  rinne_pin_and_translate_v14(uint64_t handle);
void   rinne_release_v14(uint64_t handle);

uint64_t rinne_halloc_init(const void* src, size_t len);
uint64_t rinne_absorb(void* ptr, size_t len);
bool     rinne_is_pool_addr(void* addr);

#ifdef __cplusplus
}
#endif
#endif
