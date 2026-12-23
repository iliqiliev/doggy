//go:build !windows

package disk_cache

import (
	"io/fs"
	"syscall"
)

func file_inode(fi fs.FileInfo) (uint64, bool) {
	// The Sys() method returns the underlying data source (can be nil).
	// For Unix-like systems, it's a *syscall.Stat_t.
	stat, ok := fi.Sys().(*syscall.Stat_t)
	if !ok {
		return 0, false
	}
	return uint64(stat.Ino), true
}
