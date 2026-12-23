package vt

import "errors"

// Windows has no FIFOs, the tests that need them are skipped
func mkfifo(path string) error { return errors.ErrUnsupported }
