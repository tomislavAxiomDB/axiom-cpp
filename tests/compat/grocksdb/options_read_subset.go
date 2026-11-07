// Pinned grocksdb subset; original selected method bodies. See PROVENANCE.md and LICENSE.
package grocksdb

// #include <stdlib.h>
// #include "rocksdb/c.h"
import "C"

type ReadOptions struct { c *C.rocksdb_readoptions_t; iterUpperBound, iterLowerBound, timestamp, timestampStart []byte }
func NewDefaultReadOptions() *ReadOptions {
	return newNativeReadOptions(C.rocksdb_readoptions_create())
}

func newNativeReadOptions(c *C.rocksdb_readoptions_t) *ReadOptions {
	return &ReadOptions{c: c}
}

func (opts *ReadOptions) Destroy() {
	C.rocksdb_readoptions_destroy(opts.c)
	opts.c = nil
}
