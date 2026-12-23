// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

//go:build !windows

package at

import "golang.org/x/sys/unix"

// A copy of the file descriptor, as given to kitten @ with fd:
func dup_for_password(fd uintptr) (uintptr, error) {
	n, err := unix.Dup(int(fd))
	return uintptr(n), err
}
