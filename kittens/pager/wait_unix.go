//go:build !windows

package pager

import (
	"errors"
	"os"
	"time"

	"golang.org/x/sys/unix"
)

// Wait until f can be read, or for poll_interval. The wait is only so that
// the CPU is not used while there is no data, so errors are not returned, but
// still wait so that they do not cause a busy loop.
func wait_for_data(f *os.File) {
	// not f.Fd(), as that changes f to blocking mode
	rc, err := f.SyscallConn()
	if err == nil {
		cerr := rc.Control(func(fd uintptr) {
			_, err = unix.Poll([]unix.PollFd{{Fd: int32(fd), Events: unix.POLLIN}}, int(poll_interval/time.Millisecond))
		})
		if cerr != nil {
			err = cerr
		}
	}
	if err != nil && !errors.Is(err, unix.EINTR) {
		time.Sleep(poll_interval)
	}
}
