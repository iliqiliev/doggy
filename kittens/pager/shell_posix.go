//go:build !windows

package pager

import (
	"os"
	"os/exec"

	"github.com/kovidgoyal/kitty/tools/utils/shlex"
)

// The shell that runs commands
func user_shell() string {
	if sh := os.Getenv("SHELL"); sh != "" {
		return sh
	}
	return "/bin/sh"
}

func quote_for_shell(shell, text string) string { return shlex.Quote(text) }

// The shell running the command, or an interactive shell, if it is empty
func shell_command(shell, command string) *exec.Cmd {
	if command == "" {
		return exec.Command(shell)
	}
	return exec.Command(shell, "-c", command)
}

// Only used on Windows, where the terminal is two files
type console struct{ in, out *os.File }

func (c *console) Read(p []byte) (int, error)  { return c.in.Read(p) }
func (c *console) Write(p []byte) (int, error) { return c.out.Write(p) }
func (c *console) Close() error                { return c.in.Close() }

func open_controlling_terminal() (*os.File, error) {
	return os.OpenFile("/dev/tty", os.O_RDWR, 0)
}
