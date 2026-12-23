// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

//go:build !windows

package transfer

import (
	"errors"
	"io/fs"
	"os"
	"syscall"

	"golang.org/x/sys/unix"
)

// The type, number of links and identity of a file
type file_status struct {
	is_regular, is_symlink bool
	nlink                  uint64
	id                     inode_id
	size                   int64
}

func status_from_stat(st *unix.Stat_t) file_status {
	return file_status{
		is_regular: st.Mode&unix.S_IFMT == unix.S_IFREG, is_symlink: st.Mode&unix.S_IFMT == unix.S_IFLNK,
		nlink: uint64(st.Nlink), id: inode_id{uint64(st.Dev), uint64(st.Ino)}, size: st.Size,
	}
}

// The status of the file at path, not following symlinks
func lstat_status(path string) (file_status, error) {
	var st unix.Stat_t
	if err := unix.Lstat(path, &st); err != nil {
		return file_status{}, err
	}
	return status_from_stat(&st), nil
}

func fstat_status(f *os.File) (file_status, error) {
	var st unix.Stat_t
	if err := unix.Fstat(int(f.Fd()), &st); err != nil {
		return file_status{}, err
	}
	return status_from_stat(&st), nil
}

// The identity of the file at path whose status is st, follow says whether st
// is of the target of path, if it is a symlink
func file_identity(path string, st fs.FileInfo, follow bool) (inode_id, bool) {
	if s, ok := st.Sys().(*syscall.Stat_t); ok {
		return inode_id{uint64(s.Dev), uint64(s.Ino)}, true
	}
	return inode_id{}, false
}

// Open the existing file at path for writing, failing if it is a symlink.
// O_NONBLOCK prevents hanging if path was replaced by a FIFO, it has no
// effect on regular files.
func open_for_writing_nofollow(path string) (*os.File, error) {
	return os.OpenFile(path, os.O_WRONLY|unix.O_NOFOLLOW|unix.O_NONBLOCK, 0)
}

func is_out_of_space(err error) bool {
	return errors.Is(err, unix.ENOSPC) || errors.Is(err, unix.EDQUOT) || errors.Is(err, unix.EFBIG)
}

func syscall_mode(i os.FileMode) (o uint32) {
	o |= uint32(i.Perm())
	if i&os.ModeSetuid != 0 {
		o |= unix.S_ISUID
	}
	if i&os.ModeSetgid != 0 {
		o |= unix.S_ISGID
	}
	if i&os.ModeSticky != 0 {
		o |= unix.S_ISVTX
	}
	// No mapping for Go's ModeTemporary (plan9 only).
	return
}

func (self *remote_file) apply_metadata() {
	t := unix.NsecToTimespec(int64(self.mtime))
	for {
		if err := unix.UtimesNanoAt(unix.AT_FDCWD, self.expanded_local_path, []unix.Timespec{t, t}, unix.AT_SYMLINK_NOFOLLOW); err == nil || !(errors.Is(err, unix.EINTR) || errors.Is(err, unix.EAGAIN)) {
			break
		}
	}
	if self.ftype == FileType_symlink {
		for {
			if err := unix.Fchmodat(unix.AT_FDCWD, self.expanded_local_path, syscall_mode(self.permissions), unix.AT_SYMLINK_NOFOLLOW); err == nil || !(errors.Is(err, unix.EINTR) || errors.Is(err, unix.EAGAIN)) {
				break
			}
		}
	} else if st, err := os.Lstat(self.expanded_local_path); err == nil && st.Mode()&fs.ModeSymlink == 0 {
		// Dont chmod if the path has been replaced by a symlink, as chmod
		// follows symlinks and would change the permissions of its target.
		_ = os.Chmod(self.expanded_local_path, self.permissions)
	}
}
