// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package transfer

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"time"

	"golang.org/x/sys/windows"
)

// The type, number of links and identity of a file
type file_status struct {
	is_regular, is_symlink bool
	nlink                  uint64
	id                     inode_id
	size                   int64
}

func status_of_handle(h windows.Handle) (file_status, error) {
	var info windows.ByHandleFileInformation
	if err := windows.GetFileInformationByHandle(h, &info); err != nil {
		return file_status{}, err
	}
	ans := file_status{
		nlink: uint64(info.NumberOfLinks),
		id:    inode_id{uint64(info.VolumeSerialNumber), uint64(info.FileIndexHigh)<<32 | uint64(info.FileIndexLow)},
		size:  int64(info.FileSizeHigh)<<32 | int64(info.FileSizeLow),
	}
	switch {
	case info.FileAttributes&windows.FILE_ATTRIBUTE_REPARSE_POINT != 0:
		// symlinks and junctions, as os.Lstat treats them
		ans.is_symlink = true
	case info.FileAttributes&windows.FILE_ATTRIBUTE_DIRECTORY == 0:
		ans.is_regular = true
	}
	return ans, nil
}

func open_for_attributes(path string, follow bool, access uint32) (windows.Handle, error) {
	p, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return windows.InvalidHandle, err
	}
	flags := uint32(windows.FILE_FLAG_BACKUP_SEMANTICS) // needed to open directories
	if !follow {
		flags |= windows.FILE_FLAG_OPEN_REPARSE_POINT
	}
	h, err := windows.CreateFile(p, access, windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE|windows.FILE_SHARE_DELETE, nil, windows.OPEN_EXISTING, flags, 0)
	if err != nil {
		return windows.InvalidHandle, &fs.PathError{Op: "open", Path: path, Err: err}
	}
	return h, nil
}

func stat_status(path string, follow bool) (file_status, error) {
	h, err := open_for_attributes(path, follow, windows.FILE_READ_ATTRIBUTES)
	if err != nil {
		return file_status{}, err
	}
	defer windows.CloseHandle(h)
	return status_of_handle(h)
}

// The status of the file at path, not following symlinks
func lstat_status(path string) (file_status, error) { return stat_status(path, false) }

func fstat_status(f *os.File) (file_status, error) {
	return status_of_handle(windows.Handle(f.Fd()))
}

// The identity of the file at path whose status is st, follow says whether st
// is of the target of path, if it is a symlink. The status of files has no
// identity on Windows, it is read from the file.
func file_identity(path string, st fs.FileInfo, follow bool) (inode_id, bool) {
	s, err := stat_status(path, follow)
	if err != nil {
		return inode_id{}, false
	}
	return s.id, true
}

// Open the existing file at path for writing, failing if it is a symlink. The
// file opened is checked against the path afterwards, see
// check_destination_unchanged().
func open_for_writing_nofollow(path string) (*os.File, error) {
	if st, err := lstat_status(path); err != nil {
		return nil, err
	} else if st.is_symlink {
		return nil, &fs.PathError{Op: "open", Path: path, Err: errors.New("is a symbolic link")}
	}
	return os.OpenFile(path, os.O_WRONLY, 0)
}

func is_out_of_space(err error) bool {
	return errors.Is(err, windows.ERROR_DISK_FULL) || errors.Is(err, windows.ERROR_HANDLE_DISK_FULL) || errors.Is(err, windows.ERROR_DISK_QUOTA_EXCEEDED)
}

// The number of bytes available to the user on the filesystem containing path
func available_space(path string) (uint64, error) {
	p, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return 0, err
	}
	var avail uint64
	if err = windows.GetDiskFreeSpaceEx(p, &avail, nil, nil); err != nil {
		return 0, fmt.Errorf("failed to get the free space of %s: %w", path, err)
	}
	return avail, nil
}

// Set the modification time of the file at path, not following symlinks
func set_mtime_nofollow(path string, mtime time.Time) error {
	h, err := open_for_attributes(path, false, windows.FILE_WRITE_ATTRIBUTES)
	if err != nil {
		return err
	}
	defer windows.CloseHandle(h)
	t := windows.NsecToFiletime(mtime.UnixNano())
	return windows.SetFileTime(h, nil, &t, &t)
}

func (self *remote_file) apply_metadata() {
	_ = set_mtime_nofollow(self.expanded_local_path, time.Unix(0, int64(self.mtime)))
	// Only the read only attribute of the permissions exists on Windows,
	// symlinks have no permissions
	if self.ftype != FileType_symlink {
		if st, err := os.Lstat(self.expanded_local_path); err == nil && st.Mode()&fs.ModeSymlink == 0 {
			_ = os.Chmod(self.expanded_local_path, self.permissions)
		}
	}
}
