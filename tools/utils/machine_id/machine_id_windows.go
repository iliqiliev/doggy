package machine_id

import (
	"strings"

	"golang.org/x/sys/windows/registry"
)

// The id Windows makes when it is installed, as kitty reads it in kitty/machine_id.py
func read_machine_id() (string, error) {
	key, err := registry.OpenKey(registry.LOCAL_MACHINE, `SOFTWARE\Microsoft\Cryptography`, registry.QUERY_VALUE|registry.WOW64_64KEY)
	if err != nil {
		return "", err
	}
	defer key.Close()
	ans, _, err := key.GetStringValue("MachineGuid")
	return strings.TrimSpace(ans), err
}
