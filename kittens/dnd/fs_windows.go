package dnd

import (
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"syscall"

	"golang.org/x/sys/windows"

	"github.com/kovidgoyal/kitty/tools/utils"
)

// The fields of the status of a file that identify its state
type file_stat_fields struct {
	dev, ino, nlink    uint64
	size, mtime, ctime int64 // the times in nanoseconds since the epoch
}

func stat_fields(info os.FileInfo) (ans file_stat_fields, ok bool) {
	st, ok := info.Sys().(*utils.WindowsStat)
	if !ok {
		return ans, false
	}
	return file_stat_fields{
		dev: st.Dev, ino: st.Ino, nlink: st.Nlink, size: st.Size, mtime: st.Mtim.UnixNano(), ctime: st.Ctim.UnixNano(),
	}, true
}

// Like os.Lstat but the result can be used with new_move_source
func lstat(path string) (os.FileInfo, error) { return utils.Lstat(path) }

// Open the directory at path, failing if it is a symlink
func open_dir_nofollow(path string) (*os.File, error) {
	parent, err := utils.OpenDirPath(filepath.Dir(path))
	if err != nil {
		return nil, err
	}
	defer parent.Close()
	return utils.OpenDirNoFollowAt(parent, filepath.Base(path))
}

// Open the file at path for reading, failing if it is a symlink
func open_nofollow(path string) (*os.File, error) {
	fail := func(err error) (*os.File, error) { return nil, &os.PathError{Op: "open", Path: path, Err: err} }
	p, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return fail(err)
	}
	h, err := windows.CreateFile(p, windows.GENERIC_READ, windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE, nil, windows.OPEN_EXISTING,
		windows.FILE_FLAG_BACKUP_SEMANTICS|windows.FILE_FLAG_OPEN_REPARSE_POINT, 0)
	if err != nil {
		return fail(err)
	}
	f := os.NewFile(uintptr(h), path)
	if st, err := utils.Fstat(f); err != nil || st.Mode()&os.ModeSymlink != 0 {
		f.Close()
		if err == nil {
			err = syscall.ELOOP
		}
		return fail(err)
	}
	return f, nil
}

// The path of the file of a file:// URL: C:\x for file:///C:/x and
// \\server\share\x for file://server/share/x
func path_from_file_url(u *url.URL) string {
	path := u.Path
	if u.Host != "" && !strings.EqualFold(u.Host, "localhost") {
		return filepath.Clean(`\\` + u.Host + filepath.FromSlash(path))
	}
	if len(path) > 2 && path[0] == '/' && path[2] == ':' {
		path = path[1:]
	}
	return filepath.Clean(filepath.FromSlash(path))
}
