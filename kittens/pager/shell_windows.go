package pager

import (
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"

	"github.com/kovidgoyal/kitty/tools/utils"
	"github.com/kovidgoyal/kitty/tools/utils/shlex"
)

// The shell that runs commands, as in kitty
func user_shell() string { return utils.DefaultWindowsShell() }

// The kind of the shell: cmd, powershell or posix, for shells such as bash
func shell_kind(shell string) string {
	name := strings.ToLower(filepath.Base(shell))
	name = strings.TrimSuffix(name, ".exe")
	switch name {
	case "cmd":
		return "cmd"
	case "powershell", "pwsh":
		return "powershell"
	}
	return "posix"
}

func quote_for_shell(shell, text string) string {
	switch shell_kind(shell) {
	case "cmd":
		// paths cannot contain double quotes
		return `"` + text + `"`
	case "powershell":
		return "'" + strings.ReplaceAll(text, "'", "''") + "'"
	}
	return shlex.Quote(text)
}

// The shell running the command, or an interactive shell, if it is empty
func shell_command(shell, command string) *exec.Cmd {
	cmd := exec.Command(shell)
	if command == "" {
		return cmd
	}
	switch shell_kind(shell) {
	case "cmd":
		// cmd parses its command line itself, the command is passed as is,
		// see cmd /?
		cmd.SysProcAttr = &syscall.SysProcAttr{CmdLine: syscall.EscapeArg(shell) + ` /s /c "` + command + `"`}
	case "powershell":
		cmd.Args = append(cmd.Args, "-NoProfile", "-Command", command)
	default:
		cmd.Args = append(cmd.Args, "-c", command)
	}
	return cmd
}

// The console, which is two files on Windows
type console struct{ in, out *os.File }

func (c *console) Read(p []byte) (int, error)  { return c.in.Read(p) }
func (c *console) Write(p []byte) (int, error) { return c.out.Write(p) }
func (c *console) Close() error                { return errors.Join(c.in.Close(), c.out.Close()) }

func open_controlling_terminal() (*console, error) {
	in, err := os.OpenFile("CONIN$", os.O_RDWR, 0)
	if err != nil {
		return nil, err
	}
	out, err := os.OpenFile("CONOUT$", os.O_RDWR, 0)
	if err != nil {
		in.Close()
		return nil, err
	}
	return &console{in: in, out: out}, nil
}
