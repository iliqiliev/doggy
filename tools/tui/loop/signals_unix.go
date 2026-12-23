//go:build !windows

package loop

import (
	"os"
	"time"

	"golang.org/x/sys/unix"

	"github.com/kovidgoyal/kitty/tools/tty"
)

type Signal = unix.Signal

const (
	SIGINT   = unix.SIGINT
	SIGTERM  = unix.SIGTERM
	SIGTSTP  = unix.SIGTSTP
	SIGHUP   = unix.SIGHUP
	SIGWINCH = unix.SIGWINCH
	SIGPIPE  = unix.SIGPIPE
)

func handled_signals() []os.Signal {
	return []os.Signal{SIGINT, SIGTERM, SIGTSTP, SIGHUP, SIGWINCH, SIGPIPE}
}

func kill_self(sig Signal) {
	_ = unix.Kill(os.Getpid(), sig)
	// Give the signal time to be delivered
	time.Sleep(20 * time.Millisecond)
}

func stop_self() {
	_ = unix.Kill(os.Getpid(), unix.SIGSTOP)
	time.Sleep(20 * time.Millisecond)
}

// watch_for_resize does nothing, resizes are SIGWINCH
func watch_for_resize(term *tty.Term, signal_channel chan<- os.Signal) {}
