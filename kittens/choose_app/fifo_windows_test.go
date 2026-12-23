package choose_app

import "errors"

// Windows has no FIFOs
func mkfifo(path string) error { return errors.ErrUnsupported }
