package utils

import (
	"os"
	"path/filepath"
	"testing"

	"golang.org/x/sys/windows"
)

func TestFileLock(t *testing.T) {
	path := filepath.Join(t.TempDir(), "lockfile")
	f, err := os.OpenFile(path, os.O_RDWR|os.O_CREATE, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	// Locks on Windows belong to handles, so another handle to the file,
	// in this process too, must not get it
	try_lock := func(flags uint32) error {
		other, err := os.OpenFile(path, os.O_RDWR, 0)
		if err != nil {
			t.Fatal(err)
		}
		defer other.Close()
		ol := new(windows.Overlapped)
		err = windows.LockFileEx(windows.Handle(other.Fd()), flags|windows.LOCKFILE_FAIL_IMMEDIATELY, 0, ^uint32(0), ^uint32(0), ol)
		if err == nil {
			_ = windows.UnlockFileEx(windows.Handle(other.Fd()), 0, ^uint32(0), ^uint32(0), ol)
		}
		return err
	}
	if err = LockFileExclusive(f); err != nil {
		t.Fatalf("Initial lock of %s failed with error: %s", path, err)
	}
	if err = try_lock(0); err == nil {
		t.Fatal("A shared lock was granted while the file was locked exclusively")
	}
	if err = UnlockFile(f); err != nil {
		t.Fatal(err)
	}
	if err = LockFileShared(f); err != nil {
		t.Fatal(err)
	}
	if err = try_lock(0); err != nil {
		t.Fatalf("A shared lock was refused while the file was locked shared: %s", err)
	}
	if err = try_lock(windows.LOCKFILE_EXCLUSIVE_LOCK); err == nil {
		t.Fatal("An exclusive lock was granted while the file was locked shared")
	}
	if err = UnlockFile(f); err != nil {
		t.Fatal(err)
	}
	if err = try_lock(windows.LOCKFILE_EXCLUSIVE_LOCK); err != nil {
		t.Fatalf("An exclusive lock was refused after unlocking: %s", err)
	}
}
