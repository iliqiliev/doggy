package pager

import (
	"os"
	"time"
)

// Wait for poll_interval, files cannot be polled on Windows, see wait_unix.go
func wait_for_data(f *os.File) {
	time.Sleep(poll_interval)
}
