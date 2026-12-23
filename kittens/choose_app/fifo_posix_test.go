//go:build !windows

package choose_app

import "syscall"

func mkfifo(path string) error { return syscall.Mkfifo(path, 0o600) }
