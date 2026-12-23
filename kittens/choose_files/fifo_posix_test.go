//go:build !windows

package choose_files

import (
	"os"
	"testing"

	"golang.org/x/sys/unix"
)

func make_fifo(t *testing.T, path string) {
	t.Helper()
	if err := unix.Mkfifo(path, 0o600); err != nil {
		t.Fatal(err)
	}
}

// Open the FIFO for writing without blocking, so that a reader stuck in
// open() returns
func unblock_fifo(path string) {
	if f, err := os.OpenFile(path, os.O_WRONLY|unix.O_NONBLOCK, 0); err == nil {
		f.Close()
	}
}
