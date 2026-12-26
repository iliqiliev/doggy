// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package remote_file

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"os/exec"
	"os/signal"
	"syscall"
)

// Whether files can be removed while they are open
const can_remove_open_files = false

// Files are not opened non-blocking on Windows
func set_blocking(f *os.File) error { return nil }

// remove_on_signal arranges for path to be removed if the process is
// interrupted or its console is closed, which would otherwise skip deferred
// cleanup, then exits. The returned function cancels this.
func remove_on_signal(path string) (cancel func()) {
	ch := make(chan os.Signal, 1)
	signal.Notify(ch, os.Interrupt, syscall.SIGTERM)
	done, finished := make(chan struct{}), make(chan struct{})
	go func() {
		defer close(finished)
		select {
		case <-ch:
			if err := os.Remove(path); err != nil && !errors.Is(err, fs.ErrNotExist) {
				fmt.Fprintln(os.Stderr, "Failed to remove partial download:", err)
			}
			os.Exit(1)
		case <-done:
		}
	}()
	return func() {
		signal.Stop(ch)
		close(done)
		<-finished
	}
}

// can_replace reports whether existing can be replaced by renaming staged
// over it without losing anything. Renaming loses the hard links, owner and
// security descriptor of existing and open files cannot be renamed over on
// Windows, so existing files are always written in place.
func can_replace(existing, staged *os.File) (bool, error) {
	return false, nil
}

// shell_in_domain fails, domains are not supported on Windows
func shell_in_domain(address string) (*exec.Cmd, error) {
	return nil, fmt.Errorf("cannot open files in the domain %s, domains are not supported on Windows", address)
}
