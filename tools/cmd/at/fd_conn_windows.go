// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package at

import (
	"io"
	"net"
	"os"
	"time"

	"golang.org/x/sys/windows"
)

// Not in golang.org/x/sys/windows
const (
	SO_SNDTIMEO = 0x1005
	SO_RCVTIMEO = 0x1006
	SO_TYPE     = 0x1008
)

// socket_conn is a connection over an inherited socket handle, which Go
// cannot turn into a net.Conn on Windows. Its calls block, deadlines are
// the timeouts of the socket.
type socket_conn struct {
	h      windows.Handle
	name   string
	closed bool
}

type socket_addr string

func (self socket_addr) Network() string { return "fd" }
func (self socket_addr) String() string  { return string(self) }

// conn_from_fd returns a connection over the socket inherited as the handle
// fd, see Boss.add_fd_based_remote_control() in kitty
func conn_from_fd(fd int, name string) (net.Conn, error) {
	h := windows.Handle(fd)
	// Fails for handles that are not sockets
	if _, err := windows.GetsockoptInt(h, windows.SOL_SOCKET, SO_TYPE); err != nil {
		return nil, err
	}
	return &socket_conn{h: h, name: name}, nil
}

func (self *socket_conn) translate(err error) error {
	if err == windows.WSAETIMEDOUT {
		return os.ErrDeadlineExceeded
	}
	return &net.OpError{Op: "socket", Net: "fd", Addr: socket_addr(self.name), Err: err}
}

func (self *socket_conn) Read(b []byte) (int, error) {
	if self.closed {
		return 0, net.ErrClosed
	}
	if len(b) == 0 {
		return 0, nil
	}
	buf := windows.WSABuf{Len: uint32(min(len(b), 1<<30)), Buf: &b[0]}
	var n, flags uint32
	if err := windows.WSARecv(self.h, &buf, 1, &n, &flags, nil, nil); err != nil {
		return 0, self.translate(err)
	}
	if n == 0 {
		return 0, io.EOF
	}
	return int(n), nil
}

func (self *socket_conn) Write(b []byte) (written int, err error) {
	if self.closed {
		return 0, net.ErrClosed
	}
	for len(b) > 0 {
		buf := windows.WSABuf{Len: uint32(min(len(b), 1<<30)), Buf: &b[0]}
		var n uint32
		if err = windows.WSASend(self.h, &buf, 1, &n, 0, nil, nil); err != nil {
			return written, self.translate(err)
		}
		written += int(n)
		b = b[n:]
	}
	return
}

func (self *socket_conn) Close() error {
	if self.closed {
		return nil
	}
	self.closed = true
	return windows.Closesocket(self.h)
}

func (self *socket_conn) LocalAddr() net.Addr  { return socket_addr(self.name) }
func (self *socket_conn) RemoteAddr() net.Addr { return socket_addr(self.name) }

func (self *socket_conn) set_timeout(opt int, t time.Time) error {
	ms := 0 // no timeout
	if !t.IsZero() {
		ms = max(1, int(time.Until(t)/time.Millisecond))
	}
	return windows.SetsockoptInt(self.h, windows.SOL_SOCKET, opt, ms)
}

func (self *socket_conn) SetReadDeadline(t time.Time) error  { return self.set_timeout(SO_RCVTIMEO, t) }
func (self *socket_conn) SetWriteDeadline(t time.Time) error { return self.set_timeout(SO_SNDTIMEO, t) }
func (self *socket_conn) SetDeadline(t time.Time) error {
	if err := self.SetReadDeadline(t); err != nil {
		return err
	}
	return self.SetWriteDeadline(t)
}
