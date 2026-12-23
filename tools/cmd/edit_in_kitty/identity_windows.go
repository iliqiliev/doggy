package edit_in_kitty

import (
	"fmt"
	"io/fs"
)

// file_identity identifies the version of the file, as device:inode:mtime,
// files have no inode on Windows without opening them
func file_identity(s fs.FileInfo) string {
	return fmt.Sprintf("0:0:%d", s.ModTime().UnixNano())
}
