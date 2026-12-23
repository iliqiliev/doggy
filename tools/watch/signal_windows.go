package watch

import (
	"errors"
)

// kitty cannot be signalled on Windows
func signal_kitty_to_reload_config(kitty_pid int) error {
	return errors.ErrUnsupported
}
