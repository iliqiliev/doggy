package config

import (
	"errors"

	"github.com/shirou/gopsutil/v4/process"
)

// kitty cannot be signalled on Windows
func send_reload_config_signal(p *process.Process) error {
	return errors.ErrUnsupported
}
