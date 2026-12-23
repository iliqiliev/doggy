// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package tui

import (
	"os"

	"golang.org/x/sys/windows"
)

// kitty does not pass a pipe with the token on Windows
func read_process_exit_token(val string) (string, error) {
	return "", nil
}

// stdin_for_shell is the console, when the standard input is a pipe, such as
// that of launch --stdin-source, which the program that was run before the
// shell has read till its end, so that the shell is interactive
func stdin_for_shell() *os.File {
	var mode uint32
	if windows.GetConsoleMode(windows.Handle(os.Stdin.Fd()), &mode) == nil {
		return os.Stdin
	}
	if f, err := os.OpenFile("CONIN$", os.O_RDWR, 0); err == nil {
		return f
	}
	return os.Stdin
}
