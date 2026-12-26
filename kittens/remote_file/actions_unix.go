// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

//go:build !windows

package remote_file

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"os/exec"
	"os/signal"
	"syscall"

	"github.com/kovidgoyal/kitty/tools/cmd/domain"

	"golang.org/x/sys/unix"
)

// Whether files can be removed while they are open
const can_remove_open_files = true

func set_blocking(f *os.File) error {
	return unix.SetNonblock(int(f.Fd()), false)
}

// remove_on_signal arranges for path to be removed if the process is
// terminated by SIGINT, SIGTERM or SIGHUP, which would otherwise skip deferred
// cleanup, before re-raising the signal. The returned function cancels this.
func remove_on_signal(path string) (cancel func()) {
	var sigs []os.Signal
	for _, sig := range []os.Signal{unix.SIGINT, unix.SIGTERM, unix.SIGHUP} {
		if !signal.Ignored(sig) {
			sigs = append(sigs, sig)
		}
	}
	ch := make(chan os.Signal, 1)
	signal.Notify(ch, sigs...)
	done, finished := make(chan struct{}), make(chan struct{})
	go func() {
		defer close(finished)
		select {
		case sig := <-ch:
			if err := os.Remove(path); err != nil && !errors.Is(err, fs.ErrNotExist) {
				fmt.Fprintln(os.Stderr, "Failed to remove partial download:", err)
			}
			signal.Reset(sig)
			if err := unix.Kill(os.Getpid(), sig.(syscall.Signal)); err != nil {
				fmt.Fprintln(os.Stderr, "Failed to re-raise signal:", err)
				os.Exit(1)
			}
		case <-done:
		}
	}()
	return func() {
		signal.Stop(ch)
		close(done)
		<-finished
	}
}

// can_replace reports whether existing can be replaced by renaming staged, a
// new file in the same directory, over it without losing anything: its inode
// identity (hard links), ownership, extended attributes, ACLs and file flags.
func can_replace(existing, staged *os.File) (bool, error) {
	est, err := existing.Stat()
	if err != nil {
		return false, err
	}
	sst, err := staged.Stat()
	if err != nil {
		return false, err
	}
	e, eok := est.Sys().(*syscall.Stat_t)
	s, sok := sst.Sys().(*syscall.Stat_t)
	if !est.Mode().IsRegular() || !eok || !sok || e.Nlink != 1 || e.Uid != s.Uid || e.Gid != s.Gid {
		return false, nil
	}
	return preserved_by_replacing(existing, staged)
}

// shell_in_domain returns the command that runs a shell in the domain
func shell_in_domain(address string) (*exec.Cmd, error) {
	return domain.ShellCommandFor(address)
}
