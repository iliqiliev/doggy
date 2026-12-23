package config

import (
	"github.com/kovidgoyal/kitty/tools/utils"

	"github.com/shirou/gopsutil/v4/process"
)

func send_reload_config_signal(p *process.Process) error {
	return utils.RaiseSignalInKitty(int(p.Pid), utils.KittySIGUSR1)
}
