package utils

import (
	"errors"
	"os"
	"os/exec"
	"os/signal"
	"syscall"

	"golang.org/x/sys/windows"
)

// Exec runs the program at argv0, as execve() would replace the process with
// it on POSIX systems. Windows has no exec, so the program is run with the
// same stdio and the process exits with its exit code, when it exits. Ctrl+C
// is left to the program, which gets it too.
func Exec(argv0 string, argv []string, envv []string) error {
	c := exec.Command(argv0)
	c.Args = argv
	c.Env = envv
	c.Stdin, c.Stdout, c.Stderr = os.Stdin, os.Stdout, os.Stderr
	if err := QuoteForBatchFile(c); err != nil {
		return err
	}
	signal.Ignore(os.Interrupt)
	err := c.Run()
	var ee *exec.ExitError
	if err != nil && !errors.As(err, &ee) {
		signal.Reset(os.Interrupt)
		return err
	}
	os.Exit(c.ProcessState.ExitCode())
	return nil
}

// WaitStatus is the status of an exited process, encoded as by waitpid() on
// POSIX systems, the exit code is in the second byte
func WaitStatus(ps *os.ProcessState) (int, bool) {
	return (ps.ExitCode() & 0xff) << 8, true
}

// InterruptSelf exits as if killed by SIGINT, Windows has no signals to kill with
func InterruptSelf() {
	os.Exit(130)
}

// NewSessionSysProcAttr is the attributes for starting a process in a new
// process group, the nearest Windows has to a new session, so that it does
// not get the Ctrl+C of the console
func NewSessionSysProcAttr() *syscall.SysProcAttr {
	return &syscall.SysProcAttr{CreationFlags: windows.CREATE_NEW_PROCESS_GROUP}
}

// KillProcessGroup kills p, Windows cannot kill process groups
func KillProcessGroup(p *os.Process) {
	_ = p.Kill()
}

// SuspendSelf fails, Windows has no job control
func SuspendSelf() error {
	return errors.ErrUnsupported
}
