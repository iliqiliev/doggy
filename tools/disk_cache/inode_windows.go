package disk_cache

import (
	"io/fs"

	"github.com/kovidgoyal/kitty/tools/utils"
)

// The file index, which NTFS has in place of inodes, is in the result of
// utils.Stat(), not of os.Stat()
func file_inode(fi fs.FileInfo) (uint64, bool) {
	_, ino, ok := utils.FileIdentity(fi)
	return ino, ok
}
