//go:build !windows

package utils

import (
	"os"
	"syscall"
	"time"

	"golang.org/x/sys/unix"
)

// Exec replaces the process with the program at argv0, as execve() does
func Exec(argv0 string, argv []string, envv []string) error {
	return unix.Exec(argv0, argv, envv)
}

// WaitStatus is the status of an exited process, as from waitpid()
func WaitStatus(ps *os.ProcessState) (int, bool) {
	if ws, ok := ps.Sys().(syscall.WaitStatus); ok {
		return int(ws), true
	}
	return 0, false
}

// InterruptSelf kills the process with SIGINT, as Ctrl+C would
func InterruptSelf() {
	_ = unix.Kill(os.Getpid(), unix.SIGINT)
	// Give the signal time to be delivered
	time.Sleep(20 * time.Millisecond)
}

// NewSessionSysProcAttr is the attributes for starting a process in a new session, as with setsid()
func NewSessionSysProcAttr() *syscall.SysProcAttr {
	return &syscall.SysProcAttr{Setsid: true}
}

// KillProcessGroup kills the process group that p leads, as started with NewSessionSysProcAttr()
func KillProcessGroup(p *os.Process) {
	_ = unix.Kill(-p.Pid, unix.SIGKILL)
}

// SuspendSelf stops the process, as Ctrl+Z would
func SuspendSelf() error {
	return unix.Kill(os.Getpid(), unix.SIGTSTP)
}
