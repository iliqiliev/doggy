package utils

import (
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

// The modes of Access()
const (
	R_OK = 4
	W_OK = 2
	X_OK = 1
)

// Access checks the access of the current user to path, as access() does on
// POSIX systems. Windows has no execute permission, files are executable if
// their extension is in PATHEXT. Write access is denied by the read-only
// attribute, which directories ignore. ACLs are not checked.
func Access(path string, mode uint32) error {
	s, err := os.Stat(path)
	if err != nil {
		return err
	}
	if mode&W_OK != 0 && !s.IsDir() && s.Mode().Perm()&0o200 == 0 {
		return &fs.PathError{Op: "access", Path: path, Err: fs.ErrPermission}
	}
	if mode&X_OK != 0 && !s.IsDir() && !IsExecutableExtension(path) {
		return &fs.PathError{Op: "access", Path: path, Err: fs.ErrPermission}
	}
	return nil
}

// IsExecutableExtension reports whether path has one of the extensions of executables in PATHEXT
func IsExecutableExtension(path string) bool {
	ext := strings.ToLower(filepath.Ext(path))
	if ext == "" {
		return false
	}
	pathext := os.Getenv("PATHEXT")
	if pathext == "" {
		pathext = ".COM;.EXE;.BAT;.CMD"
	}
	for x := range strings.SplitSeq(strings.ToLower(pathext), ";") {
		if x == ext {
			return true
		}
	}
	return false
}

// OwnedByCurrentUser reports whether the file of s is owned by the current
// user. Files have no owner in Go on Windows, the user profile is private.
func OwnedByCurrentUser(s fs.FileInfo) bool {
	return true
}
