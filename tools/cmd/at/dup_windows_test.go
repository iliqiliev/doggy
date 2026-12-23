// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package at

import "golang.org/x/sys/windows"

// A copy of the handle, as given to kitten @ with fd: on Windows
func dup_for_password(fd uintptr) (uintptr, error) {
	p := windows.CurrentProcess()
	var h windows.Handle
	err := windows.DuplicateHandle(p, windows.Handle(fd), p, &h, 0, false, windows.DUPLICATE_SAME_ACCESS)
	return uintptr(h), err
}
