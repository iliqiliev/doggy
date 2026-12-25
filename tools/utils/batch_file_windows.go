package utils

import (
	"errors"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"unicode"

	"golang.org/x/sys/windows"
)

// Windows runs batch files with cmd.exe, which interprets characters such as
// & and % in their arguments, which Go does not quote for it, so that a file
// name or URL given to an editor that is a batch file, such as the code.cmd of
// VS Code, could run commands. QuoteForBatchFile makes c run cmd.exe
// explicitly, with the arguments quoted for it, if c.Path is a batch file, as
// Rust does, see make_bat_command_line() in library/std/src/sys/args/windows.rs
// and win32_batch_command_line() in kitty/win32.c. Must be called before
// c.Start(), after c.Args is set.
func QuoteForBatchFile(c *exec.Cmd) error {
	name := strings.ToLower(strings.TrimRight(c.Path, ". "))
	if !strings.HasSuffix(name, ".bat") && !strings.HasSuffix(name, ".cmd") {
		return nil
	}
	if strings.Contains(c.Path, `"`) || strings.HasSuffix(c.Path, `\`) {
		return errors.New("the name of the batch file is not valid")
	}
	sysdir, err := windows.GetSystemDirectory()
	if err != nil {
		return err
	}
	var b strings.Builder
	// /e:ON for %cd:~,% below, the whole command is quoted once more
	b.WriteString(`cmd.exe /e:ON /v:OFF /d /c ""`)
	b.WriteString(c.Path)
	b.WriteString(`"`)
	if len(c.Args) > 1 {
		for _, arg := range c.Args[1:] {
			b.WriteByte(' ')
			if err := append_batch_arg(&b, arg); err != nil {
				return err
			}
		}
	}
	b.WriteString(`"`)
	if c.SysProcAttr == nil {
		c.SysProcAttr = &syscall.SysProcAttr{}
	}
	c.SysProcAttr.CmdLine = b.String()
	c.Path = filepath.Join(sysdir, "cmd.exe")
	return nil
}

func append_batch_arg(b *strings.Builder, arg string) error {
	if strings.ContainsAny(arg, "\r\n") {
		// cmd.exe ends the command line at them
		return errors.New("arguments of batch files cannot contain line breaks")
	}
	// Quoted when empty, so that it is not dropped, and when it ends with a
	// backslash, for batch files that quote %~1 themselves
	quote := arg == "" || strings.HasSuffix(arg, `\`)
	for _, c := range arg {
		// All ASCII symbols are quoted, except those known to be safe
		if (c < 128 && !unicode.IsLetter(c) && !unicode.IsDigit(c) && !strings.ContainsRune(`#$*+-./:?@\_`, c)) || unicode.IsControl(c) {
			quote = true
			break
		}
	}
	if quote {
		b.WriteByte('"')
	}
	backslashes := 0
	for _, c := range arg {
		if c == '\\' {
			backslashes++
		} else {
			if c == '"' {
				// The backslashes before a quote are doubled and the quote is doubled
				b.WriteString(strings.Repeat(`\`, backslashes))
				b.WriteByte('"')
			} else if c == '%' {
				// %cd:~,% expands to nothing, which stops cmd.exe from
				// expanding a variable named by what follows
				b.WriteString("%%cd:~,")
			}
			backslashes = 0
		}
		b.WriteRune(c)
	}
	if quote {
		b.WriteString(strings.Repeat(`\`, backslashes))
		b.WriteByte('"')
	}
	return nil
}
