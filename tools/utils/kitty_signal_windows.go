package utils

import (
	"fmt"

	"golang.org/x/sys/windows"
)

// The numbers of the signals kitty handles that Windows does not have, as in
// windows/compat/compat.h
const (
	KittySIGUSR1 = 10
	KittySIGUSR2 = 12
)

// RaiseSignalInKitty raises signo, KittySIGUSR1 or KittySIGUSR2, in the kitty
// process with this pid, by setting the event kitty creates for it, see
// win32_handle_signals() in kitty/win32.h
func RaiseSignalInKitty(pid int, signo int) error {
	name, err := windows.UTF16PtrFromString(fmt.Sprintf(`Local\kitty-signal-%d-%d`, pid, signo))
	if err != nil {
		return err
	}
	event, err := windows.OpenEvent(windows.EVENT_MODIFY_STATE, false, name)
	if err != nil {
		return fmt.Errorf("the kitty with pid %d cannot be signalled: %w", pid, err)
	}
	defer func() { _ = windows.CloseHandle(event) }()
	return windows.SetEvent(event)
}
