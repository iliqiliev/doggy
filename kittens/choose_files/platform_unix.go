//go:build !windows

package choose_files

import (
	"golang.org/x/sys/unix"
)

const name_max = unix.NAME_MAX

func display_path(path string) string { return path }

// So that opening a FIFO does not block
const o_nonblock = unix.O_NONBLOCK
