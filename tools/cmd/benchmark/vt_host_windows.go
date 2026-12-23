// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package benchmark

import (
	"github.com/kovidgoyal/kitty/tools/cli"
)

// The benchmarks with the Go VT parser read from a pty, which Windows does
// not have
func host_entry_point(root *cli.Command) {}
