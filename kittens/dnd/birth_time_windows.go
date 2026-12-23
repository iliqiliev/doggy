package dnd

import (
	"os"
	"time"

	"github.com/kovidgoyal/kitty/tools/utils"
)

// Return the birth time of the file at path, which must be the file
// described by info, or the zero time if it is unknown. On Windows it is
// known from info.
func birth_time(path string, info os.FileInfo) time.Time {
	if st, ok := info.Sys().(*utils.WindowsStat); ok {
		return st.Btim
	}
	return time.Time{}
}

// Like birth_time but with name relative to the directory parent
func birth_time_at(parent *os.File, name string, info os.FileInfo) time.Time {
	return birth_time(name, info)
}
