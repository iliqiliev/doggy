//go:build !windows

package utils

import (
	"io/fs"
	"os"
	"syscall"

	"golang.org/x/sys/unix"
)

// The modes of Access()
const (
	R_OK = unix.R_OK
	W_OK = unix.W_OK
	X_OK = unix.X_OK
)

// Access checks the access of the current user to path, as access() does
func Access(path string, mode uint32) error {
	return unix.Access(path, mode)
}

// OwnedByCurrentUser reports whether the file of s is owned by the effective user
func OwnedByCurrentUser(s fs.FileInfo) bool {
	stat, ok := s.Sys().(*syscall.Stat_t)
	return ok && int(stat.Uid) == os.Geteuid()
}
