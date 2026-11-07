// Pinned grocksdb subset; original selected method bodies. See PROVENANCE.md and LICENSE.
package grocksdb

// #include <stdlib.h>
// #include "rocksdb/c.h"
import "C"

type WriteOptions struct { c *C.rocksdb_writeoptions_t }
func NewDefaultWriteOptions() *WriteOptions {
	return newNativeWriteOptions(C.rocksdb_writeoptions_create())
}

func newNativeWriteOptions(c *C.rocksdb_writeoptions_t) *WriteOptions {
	return &WriteOptions{c: c}
}

func (opts *WriteOptions) Destroy() {
	C.rocksdb_writeoptions_destroy(opts.c)
	opts.c = nil
}
