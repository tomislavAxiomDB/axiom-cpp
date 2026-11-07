// Pinned grocksdb subset; original selected method bodies. See PROVENANCE.md and LICENSE.
package grocksdb

// #include <stdlib.h>
// #include "rocksdb/c.h"
import "C"

type Options struct { c *C.rocksdb_options_t }
func NewDefaultOptions() *Options {
	return newNativeOptions(C.rocksdb_options_create())
}

func newNativeOptions(c *C.rocksdb_options_t) *Options {
	return &Options{c: c}
}

func (opts *Options) SetCreateIfMissing(value bool) {
	C.rocksdb_options_set_create_if_missing(opts.c, boolToChar(value))
}
