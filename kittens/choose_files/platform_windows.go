package choose_files

import (
	"path/filepath"
	"strings"
)

// The longest file name in UTF-8 that NTFS allows, 255 UTF-16 units
const name_max = 255 * 3

// Windows has no FIFOs in the file system
const o_nonblock = 0

// Paths are shown and output with forward slashes, which Windows accepts too,
// except \\?\ paths, which need backslashes. The length stays the same, so
// match positions in the path remain valid.
func display_path(path string) string {
	if strings.HasPrefix(path, `\\?\`) {
		return path
	}
	return filepath.ToSlash(path)
}
