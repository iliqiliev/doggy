package at

import (
	"os"

	"golang.org/x/sys/windows"
)

// replace_stdin makes a duplicate of f the stdin of the process, so that f can be closed
func replace_stdin(f *os.File) error {
	p := windows.CurrentProcess()
	var h windows.Handle
	if err := windows.DuplicateHandle(p, windows.Handle(f.Fd()), p, &h, 0, true, windows.DUPLICATE_SAME_ACCESS); err != nil {
		return err
	}
	if err := windows.SetStdHandle(windows.STD_INPUT_HANDLE, h); err != nil {
		windows.CloseHandle(h)
		return err
	}
	os.Stdin = os.NewFile(uintptr(h), "CONIN$")
	return nil
}
