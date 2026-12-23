package loop

import (
	"os"
	"syscall"

	"github.com/kovidgoyal/kitty/tools/tty"
)

// Windows has only the signals that Go makes of console control events:
// SIGINT for Ctrl+C and Ctrl+Break, SIGTERM for closing the console, logoff
// and shutdown. Resizes are console input events, see watch_for_resize().
// The other signals are never delivered.
type Signal = syscall.Signal

const (
	SIGINT   = syscall.SIGINT
	SIGTERM  = syscall.SIGTERM
	SIGHUP   = syscall.SIGHUP
	SIGPIPE  = syscall.SIGPIPE
	SIGTSTP  = Signal(0x14)
	SIGWINCH = Signal(0x1c)
)

func handled_signals() []os.Signal {
	return []os.Signal{SIGINT, SIGTERM}
}

// kill_self exits as if killed by sig, Windows has no signals to kill with
func kill_self(sig Signal) {
	os.Exit(128 + int(sig))
}

// stop_self does nothing, Windows has no job control
func stop_self() {}

// watch_for_resize turns the resize events of the console into SIGWINCH
func watch_for_resize(term *tty.Term, signal_channel chan<- os.Signal) {
	term.OnResize = func() {
		select {
		case signal_channel <- SIGWINCH:
		default:
		}
	}
}
