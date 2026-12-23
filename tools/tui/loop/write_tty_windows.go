// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package loop

import (
	"os"

	"golang.org/x/sys/windows"

	"github.com/kovidgoyal/go-parallel"
	"github.com/kovidgoyal/kitty/tools/tty"
)

// Writes to the console block, they cannot be waited for, so the writer only
// checks for being told to quit between writes
func write_to_tty(
	pipe_r *os.File, term *tty.Term,
	job_channel <-chan write_msg, err_channel chan<- error, write_done_channel chan<- IdType,
) {
	defer func() {
		if r := recover(); r != nil {
			err_channel <- parallel.Format_stacktrace_on_panic(r, 1)
		}
	}()
	quit_event, watcher_done, err := watch_pipe(pipe_r)
	if err != nil {
		err_channel <- err
		pipe_r.Close()
		close(write_done_channel)
		return
	}
	defer func() {
		// Returns once the write end is closed, as pipe_r is being read
		pipe_r.Close()
		<-watcher_done
		_ = windows.CloseHandle(quit_event)
		close(write_done_channel)
	}()
	should_quit := func() bool {
		event, _ := windows.WaitForSingleObject(quit_event, 0)
		return event == windows.WAIT_OBJECT_0
	}

	write_all := func(data []byte) bool {
		msg := write_msg{bytes: data}
		for !msg.is_empty() {
			if should_quit() {
				return false
			}
			if err := msg.write(term); err != nil {
				err_channel <- err
				return false
			}
		}
		return true
	}

	// The console may write escape codes of its own between two writes, so
	// an unfinished escape code is kept until the write that finishes it.
	// The write it is in is done for the program, which may wait for that
	// to write the rest.
	splitter := escape_splitter{}
	for {
		data, more := <-job_channel
		if !more {
			write_all(splitter.remaining())
			break
		}
		b := data.bytes
		if b == nil {
			b = []byte(data.str)
		}
		if !write_all(splitter.feed(b)) {
			break
		}
		write_done_channel <- data.id
	}
}
