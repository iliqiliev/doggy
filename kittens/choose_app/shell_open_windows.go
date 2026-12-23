package choose_app

import (
	"runtime"
	"unsafe"

	"golang.org/x/sys/windows"
)

// SHELLEXECUTEINFOW, not in golang.org/x/sys/windows
type shell_execute_info struct {
	size        uint32
	mask        uint32
	hwnd        windows.HWND
	verb        *uint16
	file        *uint16
	parameters  *uint16
	directory   *uint16
	show        int32
	inst_app    windows.Handle
	id_list     uintptr
	class       *uint16
	key_class   windows.Handle
	hot_key     uint32
	icon_or_mon windows.Handle
	process     windows.Handle
}

const (
	see_mask_classname = 0x1
	// wait for the application to be started, as this process exits after it
	see_mask_noasync = 0x100
)

var procShellExecuteExW = windows.NewLazySystemDLL("shell32.dll").NewProc("ShellExecuteExW")

// shell_open_with_class opens the file or URL with the application of the
// class, a ProgID, as Explorer does, which also starts packaged applications
// and those started with DelegateExecute
func shell_open_with_class(class, target string) error {
	// DelegateExecute uses COM, in a single threaded apartment
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if err := windows.CoInitializeEx(0, windows.COINIT_APARTMENTTHREADED|windows.COINIT_DISABLE_OLE1DDE); err == nil {
		defer windows.CoUninitialize()
	}
	cls, err := windows.UTF16PtrFromString(class)
	if err != nil {
		return err
	}
	file, err := windows.UTF16PtrFromString(target)
	if err != nil {
		return err
	}
	// the default verb, as a double click uses. The open verb of folders
	// is run asynchronously, so that nothing is opened when this process
	// exits at once, even with SEE_MASK_NOASYNC.
	info := shell_execute_info{mask: see_mask_classname | see_mask_noasync, file: file, class: cls, show: windows.SW_SHOWNORMAL}
	info.size = uint32(unsafe.Sizeof(info))
	if r, _, err := procShellExecuteExW.Call(uintptr(unsafe.Pointer(&info))); r == 0 {
		return err
	}
	return nil
}
