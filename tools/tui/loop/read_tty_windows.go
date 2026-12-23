// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package loop

import (
	"os"

	"golang.org/x/sys/windows"

	"github.com/kovidgoyal/go-parallel"
	"github.com/kovidgoyal/kitty/tools/tty"
	"github.com/kovidgoyal/kitty/tools/utils"
)

// watch_pipe returns an event that is signaled when the write end of pipe_r
// is closed, which is how the loop tells the reader and writer to quit, as
// pipes cannot be waited for on Windows. done is closed when pipe_r is no
// longer read, after which the event can be closed.
func watch_pipe(pipe_r *os.File) (event windows.Handle, done chan struct{}, err error) {
	if event, err = windows.CreateEvent(nil, 1, 0, nil); err != nil {
		return
	}
	done = make(chan struct{})
	go func() {
		defer close(done)
		buf := make([]byte, 64)
		for {
			if _, err := pipe_r.Read(buf); err != nil {
				break
			}
		}
		_ = windows.SetEvent(event)
	}()
	return
}

func read_from_tty(pipe_r *os.File, term *tty.Term, results_channel chan<- []byte, err_channel chan<- error, quit_channel <-chan byte, leftover_channel chan<- []byte) {
	defer func() {
		if r := recover(); r != nil {
			err := parallel.Format_stacktrace_on_panic(r, 1)
			err_channel <- err
		}
	}()
	quit_event, watcher_done, err := watch_pipe(pipe_r)
	if err != nil {
		err_channel <- err
		close(results_channel)
		pipe_r.Close()
		return
	}
	defer func() {
		close(results_channel)
		// Returns once the write end is closed, as pipe_r is being read
		pipe_r.Close()
		<-watcher_done
		_ = windows.CloseHandle(quit_event)
	}()

	const bufsize = 2 * utils.DEFAULT_IO_BUFFER_SIZE
	buf := make([]byte, bufsize)
	for {
		ready, err := term.WaitForInput(quit_event, -1)
		if err != nil {
			err_channel <- err
			return
		}
		if !ready { // quit
			return
		}
		if len(buf) < 64 {
			buf = make([]byte, bufsize)
		}
		n, err := term.Read(buf)
		if err != nil {
			err_channel <- err
			return
		}
		if n == 0 {
			continue
		}
		send := buf[:n]
		buf = buf[n:]
		select {
		case results_channel <- send:
		case <-quit_channel:
			leftover_channel <- send
			return
		}
	}
}
