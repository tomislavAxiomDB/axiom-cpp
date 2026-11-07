/* Test-only ownership adapter. The pinned upstream test omits both option
 * destructors. Track only these ABI allocations, preserve explicit destroys,
 * then release leftovers after every upstream test and deferred close finishes.
 * Engine allocations and all other leak detection remain untouched. */
#include "rocksdb/c.h"
#include <pthread.h>
#include <stdlib.h>

struct owned_option {
    void* value;
    int write;
    struct owned_option* next;
};
static pthread_mutex_t ownership_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct owned_option* options;

rocksdb_readoptions_t* __real_rocksdb_readoptions_create(void);
rocksdb_writeoptions_t* __real_rocksdb_writeoptions_create(void);
void __real_rocksdb_readoptions_destroy(rocksdb_readoptions_t*);
void __real_rocksdb_writeoptions_destroy(rocksdb_writeoptions_t*);

static int retain(void* value, int write) {
    if (!value) return 0;
    struct owned_option* owner = malloc(sizeof(*owner));
    if (!owner) return 0;
    owner->value = value;
    owner->write = write;
    pthread_mutex_lock(&ownership_mutex);
    owner->next = options;
    options = owner;
    pthread_mutex_unlock(&ownership_mutex);
    return 1;
}
static void forget(void* value) {
    pthread_mutex_lock(&ownership_mutex);
    struct owned_option** owner = &options;
    while (*owner && (*owner)->value != value) owner = &(*owner)->next;
    struct owned_option* removed = *owner;
    if (removed) *owner = removed->next;
    pthread_mutex_unlock(&ownership_mutex);
    free(removed);
}
rocksdb_readoptions_t* __wrap_rocksdb_readoptions_create(void) {
    rocksdb_readoptions_t* value = __real_rocksdb_readoptions_create();
    if (retain(value, 0)) return value;
    __real_rocksdb_readoptions_destroy(value);
    return NULL;
}
rocksdb_writeoptions_t* __wrap_rocksdb_writeoptions_create(void) {
    rocksdb_writeoptions_t* value = __real_rocksdb_writeoptions_create();
    if (retain(value, 1)) return value;
    __real_rocksdb_writeoptions_destroy(value);
    return NULL;
}
void __wrap_rocksdb_readoptions_destroy(rocksdb_readoptions_t* value) {
    forget(value);
    __real_rocksdb_readoptions_destroy(value);
}
void __wrap_rocksdb_writeoptions_destroy(rocksdb_writeoptions_t* value) {
    forget(value);
    __real_rocksdb_writeoptions_destroy(value);
}
void axiom_grocksdb_release_fixture_options(size_t* reads, size_t* writes) {
    *reads = *writes = 0;
    pthread_mutex_lock(&ownership_mutex);
    struct owned_option* remaining = options;
    options = NULL;
    pthread_mutex_unlock(&ownership_mutex);
    while (remaining) {
        struct owned_option* next = remaining->next;
        if (remaining->write) {
            ++*writes;
            __real_rocksdb_writeoptions_destroy(remaining->value);
        } else {
            ++*reads;
            __real_rocksdb_readoptions_destroy(remaining->value);
        }
        free(remaining);
        remaining = next;
    }
}
