// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package tool

import (
	"github.com/kovidgoyal/kitty/kittens/dnd"
	"github.com/kovidgoyal/kitty/kittens/remote_file"
	"github.com/kovidgoyal/kitty/kittens/transfer"
	"github.com/kovidgoyal/kitty/tools/cli"
	"github.com/kovidgoyal/kitty/tools/cmd/benchmark"
)

// desktop_ui, which implements the portals of freedesktop.org, and domain,
// whose daemon passes file descriptors over UNIX sockets, are not built for
// Windows
func add_posix_only_tools(root *cli.Command) {
	// dnd
	dnd.EntryPoint(root)
	// transfer
	transfer.EntryPoint(root)
	// remote_file
	remote_file.EntryPoint(root)
	// benchmark
	benchmark.EntryPoint(root)
}
