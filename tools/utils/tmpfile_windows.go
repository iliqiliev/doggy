package utils

import (
	"io/fs"
	"os"
	"path/filepath"

	"golang.org/x/sys/windows"
)

// CreateAnonymousTemp creates a temporary file that is deleted when closed,
// files that are open cannot be deleted on Windows. The permissions are
// ignored, Windows has none.
func CreateAnonymousTemp(dir string, perms ...fs.FileMode) (*os.File, error) {
	if dir == "" {
		dir = os.TempDir()
	}
	for {
		path := filepath.Join(dir, "kitty-tmp-"+RandomFilename())
		wpath, err := windows.UTF16PtrFromString(path)
		if err != nil {
			return nil, err
		}
		h, err := windows.CreateFile(wpath, windows.GENERIC_READ|windows.GENERIC_WRITE, windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE|windows.FILE_SHARE_DELETE,
			nil, windows.CREATE_NEW, windows.FILE_ATTRIBUTE_TEMPORARY|windows.FILE_FLAG_DELETE_ON_CLOSE, 0)
		if err == windows.ERROR_FILE_EXISTS {
			continue
		}
		if err != nil {
			return nil, &fs.PathError{Op: "CreateFile", Path: path, Err: err}
		}
		return os.NewFile(uintptr(h), path), nil
	}
}
