// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

//go:build !windows

package tui

import (
	"fmt"
	"os"
	"strconv"
	"strings"

	"golang.org/x/sys/unix"
)

// Returns "" and no error if the variable is not for this process or the pipe
// is not there, as the variable is stale
func read_process_exit_token(val string) (string, error) {
	invalid := fmt.Errorf("invalid value for %s: %#v", PROCESS_EXIT_TOKEN_FD_ENV_VAR, val)
	parts := strings.Split(val, ":")
	if len(parts) != 4 {
		return "", invalid
	}
	if parts[3] != strconv.Itoa(os.Getpid()) {
		// for some other process, so do not touch the file descriptor
		return "", nil
	}
	fd, err := strconv.Atoi(parts[0])
	if err != nil || fd < 3 {
		return "", invalid
	}
	var st unix.Stat_t
	if unix.Fstat(fd, &st) != nil || st.Mode&unix.S_IFMT != unix.S_IFIFO || fmt.Sprint(st.Dev) != parts[1] || fmt.Sprint(st.Ino) != parts[2] {
		// not the pipe from kitty, so do not touch it
		return "", nil
	}
	defer unix.Close(fd)
	// kitty writes the token and closes its end before running this, so
	// reading does not block
	if err = unix.SetNonblock(fd, true); err != nil {
		return "", fmt.Errorf("failed to make the pipe in %s non-blocking: %w", PROCESS_EXIT_TOKEN_FD_ENV_VAR, err)
	}
	buf := make([]byte, 128)
	n, err := unix.Read(fd, buf)
	if err != nil {
		return "", fmt.Errorf("failed to read the token from the pipe in %s: %w", PROCESS_EXIT_TOKEN_FD_ENV_VAR, err)
	}
	token := string(buf[:max(n, 0)])
	if token == "" || len(token) >= len(buf) {
		return "", fmt.Errorf("invalid token length in the pipe in %s: %d", PROCESS_EXIT_TOKEN_FD_ENV_VAR, len(token))
	}
	for _, ch := range token {
		// it is put into an escape code
		if !(('0' <= ch && ch <= '9') || ('a' <= ch && ch <= 'z') || ('A' <= ch && ch <= 'Z')) {
			return "", fmt.Errorf("invalid token in the pipe in %s", PROCESS_EXIT_TOKEN_FD_ENV_VAR)
		}
	}
	return token, nil
}

// stdin_for_shell is the standard input, as the shell gets it on POSIX systems
func stdin_for_shell() *os.File {
	return os.Stdin
}
