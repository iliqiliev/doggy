// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package tui

// kitty does not pass a pipe with the token on Windows
func read_process_exit_token(val string) (string, error) {
	return "", nil
}
