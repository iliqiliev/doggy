package ssh

import (
	"io/fs"
	"syscall"
	"time"
)

// Windows has no change time, the creation time is the nearest
func access_and_change_times(path string, st fs.FileInfo) (atime, ctime time.Time) {
	if s, ok := st.Sys().(*syscall.Win32FileAttributeData); ok {
		atime, ctime = time.Unix(0, s.LastAccessTime.Nanoseconds()), time.Unix(0, s.CreationTime.Nanoseconds())
	}
	return
}

// Hard links are not detected on Windows, where files have no inode without opening them
func unique_id(st fs.FileInfo) (file_unique_id, bool) {
	return file_unique_id{}, false
}
