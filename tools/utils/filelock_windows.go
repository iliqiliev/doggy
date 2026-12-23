package utils

import (
	"io/fs"
	"os"

	"golang.org/x/sys/windows"
)

// Locks all of the file, as flock() does on POSIX systems

func lock_file(f *os.File, flags uint32, opname string) error {
	ol := new(windows.Overlapped)
	if err := windows.LockFileEx(windows.Handle(f.Fd()), flags, 0, ^uint32(0), ^uint32(0), ol); err != nil {
		return &fs.PathError{Op: opname, Path: f.Name(), Err: err}
	}
	return nil
}

func LockFileShared(f *os.File) error {
	return lock_file(f, 0, "shared LockFileEx()")
}

func LockFileExclusive(f *os.File) error {
	return lock_file(f, windows.LOCKFILE_EXCLUSIVE_LOCK, "exclusive LockFileEx()")
}

func UnlockFile(f *os.File) error {
	ol := new(windows.Overlapped)
	if err := windows.UnlockFileEx(windows.Handle(f.Fd()), 0, ^uint32(0), ^uint32(0), ol); err != nil {
		return &fs.PathError{Op: "UnlockFileEx()", Path: f.Name(), Err: err}
	}
	return nil
}
