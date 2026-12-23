//go:build !windows

package ssh

import (
	"io/fs"
	"syscall"
	"time"

	"golang.org/x/sys/unix"
)

// The names of the fields of syscall.Stat_t vary between platforms, not those of unix.Stat_t
func access_and_change_times(path string, st fs.FileInfo) (atime, ctime time.Time) {
	var s unix.Stat_t
	if unix.Lstat(path, &s) == nil {
		atime, ctime = time.Unix(s.Atim.Unix()), time.Unix(s.Ctim.Unix())
	}
	return
}

func unique_id(st fs.FileInfo) (file_unique_id, bool) {
	if s, ok := st.Sys().(*syscall.Stat_t); ok {
		return file_unique_id{dev: uint64(s.Dev), inode: uint64(s.Ino)}, true
	}
	return file_unique_id{}, false
}
