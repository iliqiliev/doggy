//go:build !windows

package edit_in_kitty

import (
	"fmt"
	"io/fs"
	"syscall"
)

// file_identity identifies the version of the file, as device:inode:mtime
func file_identity(s fs.FileInfo) string {
	var dev, ino uint64
	if st, ok := s.Sys().(*syscall.Stat_t); ok {
		dev, ino = uint64(st.Dev), uint64(st.Ino)
	}
	return fmt.Sprintf("%d:%d:%d", dev, ino, s.ModTime().UnixNano())
}
