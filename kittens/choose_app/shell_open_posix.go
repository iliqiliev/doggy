//go:build !windows

package choose_app

import "errors"

func shell_open_with_class(class, target string) error {
	return errors.New("opening files with the classes of the registry is only supported on Windows")
}
