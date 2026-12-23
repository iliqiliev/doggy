//go:build !windows

package dnd

import (
	"io/fs"
	"net/url"
	"os"
	"path/filepath"

	"golang.org/x/sys/unix"

	"github.com/kovidgoyal/kitty/tools/utils"
)

// The fields of the status of a file that identify its state
type file_stat_fields struct {
	dev, ino, nlink    uint64
	size, mtime, ctime int64 // the times in nanoseconds since the epoch
}

func stat_fields(info os.FileInfo) (ans file_stat_fields, ok bool) {
	st, ok := info.Sys().(*unix.Stat_t)
	if !ok {
		return ans, false
	}
	return file_stat_fields{
		dev: uint64(st.Dev), ino: uint64(st.Ino), nlink: uint64(st.Nlink), size: st.Size, mtime: st.Mtim.Nano(), ctime: st.Ctim.Nano(),
	}, true
}

// Like os.Lstat but the result can be used with new_move_source
func lstat(path string) (os.FileInfo, error) {
	var st unix.Stat_t
	var err error
	for {
		if err = unix.Lstat(path, &st); err != unix.EINTR {
			break
		}
	}
	if err != nil {
		return nil, &fs.PathError{Op: "lstat", Path: path, Err: err}
	}
	return utils.NewUnixFileInfo(filepath.Base(path), &st), nil
}

// Open the directory at path, failing if it is a symlink
func open_dir_nofollow(path string) (*os.File, error) {
	return os.OpenFile(path, os.O_RDONLY|unix.O_DIRECTORY|unix.O_NOFOLLOW, 0)
}

// Open the file at path for reading, failing if it is a symlink
func open_nofollow(path string) (*os.File, error) {
	return os.OpenFile(path, os.O_RDONLY|unix.O_NOFOLLOW, 0)
}

// The path of the file of a file:// URL
func path_from_file_url(u *url.URL) string { return filepath.Clean(u.Path) }
