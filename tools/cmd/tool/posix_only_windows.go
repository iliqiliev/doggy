// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package tool

import (
	"github.com/kovidgoyal/kitty/kittens/remote_file"
	"github.com/kovidgoyal/kitty/kittens/transfer"
	"github.com/kovidgoyal/kitty/tools/cli"
	"github.com/kovidgoyal/kitty/tools/cmd/benchmark"
)

// TODO: port dnd, which use POSIX file and terminal
// APIs, to Windows. desktop_ui implements the portals of freedesktop.org.
func add_posix_only_tools(root *cli.Command) {
	// transfer
	transfer.EntryPoint(root)
	// remote_file
	remote_file.EntryPoint(root)
	// benchmark
	benchmark.EntryPoint(root)
}
