//go:build !windows

package at

import (
	"os"

	"golang.org/x/sys/unix"
)

// replace_stdin makes f the stdin of the process
func replace_stdin(f *os.File) error {
	return unix.Dup2(int(f.Fd()), int(os.Stdin.Fd()))
}
