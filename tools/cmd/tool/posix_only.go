// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

//go:build !windows

package tool

import (
	"github.com/kovidgoyal/kitty/kittens/desktop_ui"
	"github.com/kovidgoyal/kitty/kittens/dnd"
	"github.com/kovidgoyal/kitty/kittens/remote_file"
	"github.com/kovidgoyal/kitty/kittens/transfer"
	"github.com/kovidgoyal/kitty/tools/cli"
	"github.com/kovidgoyal/kitty/tools/cmd/benchmark"
	"github.com/kovidgoyal/kitty/tools/cmd/domain"
)

// The tools that are not yet ported to Windows
func add_posix_only_tools(root *cli.Command) {
	// dnd
	dnd.EntryPoint(root)
	// transfer
	transfer.EntryPoint(root)
	// remote_file
	remote_file.EntryPoint(root)
	// desktop_ui
	desktop_ui.EntryPoint(root)
	// benchmark
	benchmark.EntryPoint(root)
	// domain
	domain.EntryPoint(root)
}
