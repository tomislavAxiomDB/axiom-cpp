package grocksdb

import (
	"fmt"
	"os"
	"testing"
)

// The exact upstream test bodies finish first. This fixture owns the native
// option handles they omit destroying; it never disables leak detection.
func TestMain(m *testing.M) {
	code := m.Run()
	reads, writes := releaseFixtureOptions()
	fmt.Fprintf(os.Stderr, "fixture cleanup: %d read options, %d write options\n", reads, writes)
	if code == 0 && (reads != 1 || writes != 1) {
		fmt.Fprintln(os.Stderr, "unexpected ownership pattern in pinned upstream test")
		code = 1
	}
	os.Exit(code)
}
