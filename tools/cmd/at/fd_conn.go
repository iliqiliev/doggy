// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

//go:build !windows

package at

import (
	"net"
	"os"
)

// conn_from_fd returns a connection over the socket inherited as the file
// descriptor fd, which it closes, the connection uses a duplicate of it
func conn_from_fd(fd int, name string) (net.Conn, error) {
	f := os.NewFile(uintptr(fd), name)
	defer f.Close()
	return net.FileConn(f)
}
