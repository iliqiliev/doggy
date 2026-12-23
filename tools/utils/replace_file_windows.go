package utils

import (
	"errors"
	"os"
	"time"

	"golang.org/x/sys/windows"
)

// Rename src to dest, replacing any file at dest. Windows does not replace
// a file that is open without FILE_SHARE_DELETE, as files opened by Go and
// most other programs are, often only for a moment, by readers, virus
// scanners or the indexer, so the rename is retried for a while, as the Go
// toolchain does.
func ReplaceFile(src, dest string) (err error) {
	delay := time.Millisecond
	deadline := time.Now().Add(2 * time.Second)
	for {
		if err = os.Rename(src, dest); err == nil {
			return
		}
		if !errors.Is(err, windows.ERROR_ACCESS_DENIED) && !errors.Is(err, windows.ERROR_SHARING_VIOLATION) && !errors.Is(err, windows.ERROR_LOCK_VIOLATION) {
			return
		}
		if time.Now().Add(delay).After(deadline) {
			return
		}
		time.Sleep(delay)
		if delay *= 2; delay > 100*time.Millisecond {
			delay = 100 * time.Millisecond
		}
	}
}
