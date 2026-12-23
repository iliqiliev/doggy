package watch

import (
	"github.com/kovidgoyal/kitty/tools/utils"
)

func signal_kitty_to_reload_config(kitty_pid int) error {
	return utils.RaiseSignalInKitty(kitty_pid, utils.KittySIGUSR1)
}
