package disk_cache

import (
	"io/fs"
)

// The file index of NTFS needs the file to be opened, size and modification time are enough
func file_inode(fi fs.FileInfo) (uint64, bool) {
	return 0, false
}
