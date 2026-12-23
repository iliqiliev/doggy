package utils

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
)

var _ = fmt.Print

// Windows has no *at functions for programs, so these work with the path of
// the directory, joined with the name. Files are opened without
// FILE_SHARE_DELETE, as os.Open does, so an open directory, and the
// directories above it, cannot be renamed or removed: its path keeps
// referring to it while it is open.

func path_at(dir *os.File, name string) string {
	for _, x := range strings.FieldsFunc(name, func(r rune) bool { return r == '/' || r == '\\' }) {
		if x == ".." {
			// The parent of the directory itself, not of the path it was
			// opened with, which can be through a link
			if fp, err := final_path(dir); err == nil {
				return filepath.Join(fp, name)
			}
			break
		}
	}
	return filepath.Join(dir.Name(), name)
}

const file_name_normalized, volume_name_dos = 0, 0

// The path of the open file f, with links resolved
func final_path(f *os.File) (string, error) {
	buf := make([]uint16, windows.MAX_LONG_PATH)
	n, err := windows.GetFinalPathNameByHandle(windows.Handle(f.Fd()), &buf[0], uint32(len(buf)), file_name_normalized|volume_name_dos)
	if err != nil {
		return "", err
	}
	if n >= uint32(len(buf)) {
		return "", windows.ERROR_INSUFFICIENT_BUFFER
	}
	ans := windows.UTF16ToString(buf[:n])
	// \\?\C:\x is C:\x and \\?\UNC\server\share is \\server\share
	if rest, found := strings.CutPrefix(ans, `\\?\UNC\`); found {
		return `\\` + rest, nil
	}
	return strings.TrimPrefix(ans, `\\?\`), nil
}

// The status of a file, as Sys() of the os.FileInfo returned by StatAt,
// LstatAt and Fstat
type WindowsStat struct {
	Dev, Ino, Nlink        uint64
	Size                   int64
	Attributes, ReparseTag uint32
	Atim, Mtim, Ctim, Btim time.Time // Ctim is the time of the last change of the metadata
}

type WindowsFileInfo struct {
	name string
	mode os.FileMode
	stat *WindowsStat
}

func (m *WindowsFileInfo) Name() string       { return m.name }
func (m *WindowsFileInfo) Size() int64        { return m.stat.Size }
func (m *WindowsFileInfo) Mode() os.FileMode  { return m.mode }
func (m *WindowsFileInfo) ModTime() time.Time { return m.stat.Mtim }
func (m *WindowsFileInfo) IsDir() bool        { return m.Mode().IsDir() }
func (m *WindowsFileInfo) Sys() any           { return m.stat }

// Symbolic links and junctions are both links to other paths
func is_link_tag(tag uint32) bool {
	return tag == windows.IO_REPARSE_TAG_SYMLINK || tag == windows.IO_REPARSE_TAG_MOUNT_POINT
}

const io_reparse_tag_af_unix = 0x80000023

type file_basic_info struct {
	CreationTime, LastAccessTime, LastWriteTime, ChangeTime int64
	FileAttributes                                          uint32
	_                                                       uint32
}

type file_attribute_tag_info struct {
	FileAttributes, ReparseTag uint32
}

func filetime_to_time(ft int64) time.Time {
	if ft == 0 {
		return time.Time{}
	}
	f := windows.Filetime{LowDateTime: uint32(ft), HighDateTime: uint32(uint64(ft) >> 32)}
	return time.Unix(0, f.Nanoseconds())
}

func stat_handle(h windows.Handle, name string) (*WindowsFileInfo, error) {
	var info windows.ByHandleFileInformation
	if err := windows.GetFileInformationByHandle(h, &info); err != nil {
		return nil, err
	}
	st := &WindowsStat{
		Dev: uint64(info.VolumeSerialNumber), Ino: uint64(info.FileIndexHigh)<<32 | uint64(info.FileIndexLow),
		Nlink: uint64(info.NumberOfLinks), Size: int64(info.FileSizeHigh)<<32 | int64(info.FileSizeLow),
		Attributes: info.FileAttributes,
		Atim:       time.Unix(0, info.LastAccessTime.Nanoseconds()), Mtim: time.Unix(0, info.LastWriteTime.Nanoseconds()),
		Btim: time.Unix(0, info.CreationTime.Nanoseconds()),
	}
	var basic file_basic_info
	if windows.GetFileInformationByHandleEx(h, windows.FileBasicInfo, (*byte)(unsafe.Pointer(&basic)), uint32(unsafe.Sizeof(basic))) == nil {
		st.Ctim = filetime_to_time(basic.ChangeTime)
	} else {
		st.Ctim = st.Mtim
	}
	if info.FileAttributes&windows.FILE_ATTRIBUTE_REPARSE_POINT != 0 {
		var tag file_attribute_tag_info
		if windows.GetFileInformationByHandleEx(h, windows.FileAttributeTagInfo, (*byte)(unsafe.Pointer(&tag)), uint32(unsafe.Sizeof(tag))) == nil {
			st.ReparseTag = tag.ReparseTag
		}
	}
	ans := &WindowsFileInfo{name: name, stat: st}
	switch {
	case is_link_tag(st.ReparseTag):
		ans.mode = os.ModeSymlink | 0o777
	case st.ReparseTag == io_reparse_tag_af_unix:
		ans.mode = os.ModeSocket | 0o666
	case info.FileAttributes&windows.FILE_ATTRIBUTE_DIRECTORY != 0:
		ans.mode = os.ModeDir | 0o777
	default:
		ans.mode = 0o666
		if info.FileAttributes&windows.FILE_ATTRIBUTE_READONLY != 0 {
			ans.mode = 0o444
		}
	}
	return ans, nil
}

// Open a handle to the file at path that can only be used to query its
// attributes, without following a link at path when follow is false
func open_for_attributes(path string, follow bool) (windows.Handle, error) {
	p, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return windows.InvalidHandle, err
	}
	flags := uint32(windows.FILE_FLAG_BACKUP_SEMANTICS) // needed for directories
	if !follow {
		flags |= windows.FILE_FLAG_OPEN_REPARSE_POINT
	}
	return windows.CreateFile(p, windows.FILE_READ_ATTRIBUTES, windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE|windows.FILE_SHARE_DELETE, nil, windows.OPEN_EXISTING, flags, 0)
}

func stat_path(path, name string, follow bool) (*WindowsFileInfo, error) {
	h, err := open_for_attributes(path, follow)
	if err != nil {
		return nil, err
	}
	defer windows.CloseHandle(h)
	return stat_handle(h, name)
}

// Identify a file by volume and file index
func FileIdentity(info os.FileInfo) (dev, ino uint64, ok bool) {
	if s, ok := info.Sys().(*WindowsStat); ok {
		return s.Dev, s.Ino, true
	}
	return 0, 0, false
}

// Like f.Stat() but the result can be used with FileIdentity
func Fstat(f *os.File) (os.FileInfo, error) {
	ans, err := stat_handle(windows.Handle(f.Fd()), filepath.Base(f.Name()))
	if err != nil {
		return nil, &os.PathError{Op: "fstat", Path: f.Name(), Err: err}
	}
	return ans, nil
}

// Like os.Stat but the result can be used with FileIdentity
func Stat(path string) (os.FileInfo, error) {
	ans, err := stat_path(path, filepath.Base(path), true)
	if err != nil {
		return nil, &os.PathError{Op: "stat", Path: path, Err: err}
	}
	return ans, nil
}

// Like os.Lstat but the result can be used with FileIdentity
func Lstat(path string) (os.FileInfo, error) {
	ans, err := stat_path(path, filepath.Base(path), false)
	if err != nil {
		return nil, &os.PathError{Op: "lstat", Path: path, Err: err}
	}
	return ans, nil
}

// Open the directory at path
func OpenDirPath(path string) (*os.File, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	if st, err := Fstat(f); err != nil || !st.IsDir() {
		f.Close()
		if err == nil {
			err = &os.PathError{Op: "open", Path: path, Err: syscall.ENOTDIR}
		}
		return nil, err
	}
	return f, nil
}

func device_number(info os.FileInfo) uint64 { return 0 }

// MkdirAt creates a new subdirectory named 'name' inside the directory
// pointed to by parentDir.
func MkdirAt(parentDir *os.File, name string, perm os.FileMode) error {
	path := path_at(parentDir, name)
	if err := os.Mkdir(path, perm); err != nil {
		var pe *fs.PathError
		if errors.As(err, &pe) {
			pe.Op = "mkdirat"
		}
		return err
	}
	return nil
}

// OpenAt opens a file relative to the directory pointed to by dirFile.
// Matches the behavior of os.Open (read-only).
func OpenAt(dirFile *os.File, name string) (*os.File, error) {
	return os.Open(path_at(dirFile, name))
}

// Opens a directory relative to the directory pointed to by dirFile.
// Matches the behavior of os.Open (read-only).
func OpenDirAt(dirFile *os.File, name string) (*os.File, error) {
	return OpenDirPath(path_at(dirFile, name))
}

// Create a symlink named name in the directory pointed to by dirFile. The
// target of the symlink is set to target
func SymlinkAt(dirFile *os.File, name, target string) error {
	return SymlinkOfTypeAt(dirFile, name, target, 0)
}

// Like SymlinkAt with the type of the target, 1 for a file and 2 for a
// directory, or 0 to look at the target. Windows makes links to directories
// differently from links to files, and links to targets that do not exist
// are links to files.
func SymlinkOfTypeAt(dirFile *os.File, name, target string, target_type int) error {
	path := path_at(dirFile, name)
	// Windows only follows relative targets with its own separator
	target = filepath.FromSlash(target)
	fail := func(err error) error { return &fs.PathError{Op: "symlinkat", Path: path, Err: err} }
	if target_type == 0 {
		if err := os.Symlink(target, path); err != nil {
			return fail(errors.Unwrap(err))
		}
		return nil
	}
	pp, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return fail(err)
	}
	pt, err := windows.UTF16PtrFromString(target)
	if err != nil {
		return fail(err)
	}
	const symbolic_link_flag_allow_unprivileged_create = 0x2
	flags := uint32(symbolic_link_flag_allow_unprivileged_create)
	if target_type == 2 {
		flags |= windows.SYMBOLIC_LINK_FLAG_DIRECTORY
	}
	if err = windows.CreateSymbolicLink(pp, pt, flags); err != nil {
		return fail(err)
	}
	return nil
}

// CreateAt creates or truncates a file relative to the directory pointed to by dirFile.
// Matches the behavior of os.Create (read-write, creates if doesn't exist, truncates).
func CreateAt(dirFile *os.File, name string, permissions os.FileMode) (*os.File, error) {
	return os.OpenFile(path_at(dirFile, name), os.O_RDWR|os.O_CREATE|os.O_TRUNC, permissions)
}

// CreateExclusiveAt creates a file relative to the directory pointed to by
// dirFile. Fails if a directory entry with the same name already exists.
func CreateExclusiveAt(dirFile *os.File, name string, permissions os.FileMode) (*os.File, error) {
	return os.OpenFile(path_at(dirFile, name), os.O_RDWR|os.O_CREATE|os.O_EXCL, permissions)
}

// Opens a directory relative to the directory pointed to by dirFile. Fails if
// name is a symlink, even one pointing to a directory.
func OpenDirNoFollowAt(dirFile *os.File, name string) (*os.File, error) {
	path := path_at(dirFile, name)
	fail := func(err error) (*os.File, error) {
		return nil, &os.PathError{Op: "openat", Path: path, Err: err}
	}
	p, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return fail(err)
	}
	// The sharing of os.Open, so that the directory cannot be renamed while it is open
	h, err := windows.CreateFile(p, windows.GENERIC_READ, windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE, nil, windows.OPEN_EXISTING,
		windows.FILE_FLAG_BACKUP_SEMANTICS|windows.FILE_FLAG_OPEN_REPARSE_POINT, 0)
	if err != nil {
		return fail(err)
	}
	st, err := stat_handle(h, name)
	if err == nil {
		switch {
		case st.mode&os.ModeSymlink != 0:
			err = syscall.ELOOP
		case !st.IsDir():
			err = syscall.ENOTDIR
		}
	}
	if err != nil {
		windows.CloseHandle(h)
		return fail(err)
	}
	return os.NewFile(uintptr(h), path), nil
}

// Create the specified directory, open it and return the file object. If the
// directory already exists, it is opened and returned, without changing its
// permissions, matching the behavior of CreateAt(). Fails if name is a
// symlink, it is never followed.
func CreateDirAt(parent *os.File, name string, permissions os.FileMode) (*os.File, error) {
	if err := MkdirAt(parent, name, permissions); err != nil && !errors.Is(err, fs.ErrExist) {
		return nil, err
	}
	return OpenDirNoFollowAt(parent, name)
}

// Create the specified directory, open it and return the file object. Fails
// if a directory entry with the same name already exists.
func CreateExclusiveDirAt(parent *os.File, name string, permissions os.FileMode) (*os.File, error) {
	if err := MkdirAt(parent, name, permissions); err != nil {
		return nil, err
	}
	return OpenDirNoFollowAt(parent, name)
}

// Get file info relative to the parent directory, follows symlinks
func StatAt(dirFile *os.File, name string) (os.FileInfo, error) {
	path := path_at(dirFile, name)
	ans, err := stat_path(path, name, true)
	if err != nil {
		return nil, &os.PathError{Op: "statat", Path: path, Err: err}
	}
	return ans, nil
}

// Get file info relative to the parent directory, does not follow symlinks
func LstatAt(dirFile *os.File, name string) (os.FileInfo, error) {
	path := path_at(dirFile, name)
	ans, err := stat_path(path, name, false)
	if err != nil {
		return nil, &os.PathError{Op: "lstatat", Path: path, Err: err}
	}
	return ans, nil
}

// Remove file relative to parent directory, fails for directories
func UnlinkAt(parent *os.File, name string) error {
	path := path_at(parent, name)
	fail := func(err error) error { return &os.PathError{Op: "unlinkat", Path: path, Err: err} }
	st, err := stat_path(path, name, false)
	if err != nil {
		return fail(err)
	}
	if st.IsDir() {
		return fail(syscall.EISDIR)
	}
	p, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return fail(err)
	}
	if st.stat.Attributes&windows.FILE_ATTRIBUTE_DIRECTORY != 0 {
		// Links to directories are removed as directories
		err = windows.RemoveDirectory(p)
	} else {
		if st.stat.Attributes&windows.FILE_ATTRIBUTE_READONLY != 0 {
			// As on Unix, where read-only files can be removed
			_ = windows.SetFileAttributes(p, st.stat.Attributes&^windows.FILE_ATTRIBUTE_READONLY)
		}
		err = windows.DeleteFile(p)
	}
	if err != nil {
		return fail(err)
	}
	return nil
}

// Remove empty directory relative to parent directory
func RemoveDirAt(parent *os.File, name string) error {
	path := path_at(parent, name)
	p, err := windows.UTF16PtrFromString(path)
	if err == nil {
		err = windows.RemoveDirectory(p)
	}
	if err != nil {
		if err == windows.ERROR_DIR_NOT_EMPTY {
			err = syscall.ENOTEMPTY
		}
		return &os.PathError{Op: "unlinkat", Path: path, Err: err}
	}
	return nil
}

// Create a hardlink pointing to oldname called newname relative to the
// specified directories. If oldname is a symlink, the hard link points to its
// target when follow_symlinks is true otherwise to it.
func LinkAt(oldparent *os.File, oldname string, newparent *os.File, newname string, follow_symlinks bool) error {
	old, new := path_at(oldparent, oldname), path_at(newparent, newname)
	fail := func(err error) error {
		return &os.PathError{Op: "linkat", Path: fmt.Sprintf("%s -> %s", new, old), Err: err}
	}
	if follow_symlinks {
		if st, err := stat_path(old, oldname, false); err != nil {
			return fail(err)
		} else if st.mode&os.ModeSymlink != 0 {
			if old, err = filepath.EvalSymlinks(old); err != nil {
				return fail(err)
			}
		}
	}
	po, err := windows.UTF16PtrFromString(old)
	if err != nil {
		return fail(err)
	}
	pn, err := windows.UTF16PtrFromString(new)
	if err != nil {
		return fail(err)
	}
	if err = windows.CreateHardLink(pn, po, 0); err != nil {
		return fail(err)
	}
	return nil
}

func DupFile(f *os.File) (*os.File, error) {
	proc := windows.CurrentProcess()
	var h windows.Handle
	if err := windows.DuplicateHandle(proc, windows.Handle(f.Fd()), proc, &h, 0, false, windows.DUPLICATE_SAME_ACCESS); err != nil {
		return nil, &os.PathError{Op: "dup", Path: f.Name(), Err: err}
	}
	return os.NewFile(uintptr(h), f.Name()), nil
}

// The target of the symlink, with / as the separator, as on other platforms
func ReadLinkAt(parent *os.File, name string) (string, error) {
	path := path_at(parent, name)
	ans, err := os.Readlink(path)
	if err != nil {
		return "", &os.PathError{Op: "readlinkat", Path: path, Err: errors.Unwrap(err)}
	}
	return filepath.ToSlash(ans), nil
}

func move_file(old, new string, flags uint32) error {
	po, err := windows.UTF16PtrFromString(old)
	if err != nil {
		return err
	}
	pn, err := windows.UTF16PtrFromString(new)
	if err != nil {
		return err
	}
	return windows.MoveFileEx(po, pn, flags)
}

func RenameAt(old_parent *os.File, old_name string, new_parent *os.File, new_name string) error {
	old, new := path_at(old_parent, old_name), path_at(new_parent, new_name)
	err := move_file(old, new, windows.MOVEFILE_REPLACE_EXISTING)
	if err == windows.ERROR_ACCESS_DENIED {
		// As on Unix, an empty directory is replaced by a directory
		if ost, oerr := stat_path(old, old_name, false); oerr == nil && ost.IsDir() {
			if nst, nerr := stat_path(new, new_name, false); nerr == nil && nst.IsDir() {
				if pn, perr := windows.UTF16PtrFromString(new); perr == nil && windows.RemoveDirectory(pn) == nil {
					err = move_file(old, new, 0)
				}
			}
		}
	}
	if err != nil {
		return &os.LinkError{Op: "renameat", Old: old, New: new, Err: err}
	}
	return nil
}

// RenameNoReplaceAt atomically renames old_name to new_name, failing with an
// error matching fs.ErrExist if new_name already exists.
func RenameNoReplaceAt(old_parent *os.File, old_name string, new_parent *os.File, new_name string) error {
	old, new := path_at(old_parent, old_name), path_at(new_parent, new_name)
	if err := move_file(old, new, 0); err != nil {
		return &os.LinkError{Op: "renameat_noreplace", Old: old, New: new, Err: err}
	}
	return nil
}

func MknodAt(parent *os.File, name string, mode os.FileMode, dev uint64) error {
	return &os.PathError{Op: "mknodat", Path: path_at(parent, name), Err: errors.ErrUnsupported}
}
