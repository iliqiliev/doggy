// License: GPLv3 Copyright: 2026, Kovid Goyal, <kovid at kovidgoyal.net>

package tty

// The terminal on Windows is the console of the process, which inside kitty
// is ConPTY. Its input and output are separate handles, CONIN$ and CONOUT$.
// The state of the terminal is the modes of the two, which the
// TermiosOperations change as they change termios on POSIX systems. In raw
// mode the console turns input into VT sequences, which it delivers as key
// events of their characters, so input is read as INPUT_RECORDs. This makes
// it possible to wait for input without the risk of blocking on events that
// produce no characters, and to learn of resizes, which are events too.

import (
	"errors"
	"fmt"
	"io"
	"os"
	"regexp"
	"strconv"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unicode/utf16"
	"unicode/utf8"
	"unsafe"

	"golang.org/x/sys/windows"
)

// Termios is the state of a terminal: the modes of the console
type Termios struct {
	InMode, OutMode uint32
	// For reads, as VMIN and VTIME: zero blocks until there is input
	ReadTimeout time.Duration
}

// Winsize is the size of a terminal. The size in pixels is not known on Windows.
type Winsize struct {
	Row, Col, Xpixel, Ypixel uint16
}

const cp_utf8 = 65001

type Term struct {
	os_file *os.File // CONOUT$
	in      *os.File // CONIN$
	states  []Termios
	current Termios
	pending []byte // characters read but not returned yet
	// The output code page of the console before it was opened, to restore
	// on close, when it was not UTF-8
	original_output_cp uint32
	// Called when the console is resized, from the goroutine reading it
	OnResize func()
}

type TermiosOperation func(t *Termios)

func is_temporary_error(err error) bool {
	return errors.Is(err, syscall.EINTR) || errors.Is(err, io.ErrShortWrite)
}

func IsTerminal(fd uintptr) bool {
	var mode uint32
	return windows.GetConsoleMode(windows.Handle(fd), &mode) == nil
}

func SetReadTimeout(d time.Duration) TermiosOperation {
	return func(t *Termios) {
		t.ReadTimeout = max(0, d)
	}
}

var SetBlockingRead TermiosOperation = SetReadTimeout(0)

var SetNoCanonical TermiosOperation = func(t *Termios) {
	// The console echoes only in line mode
	t.InMode &^= windows.ENABLE_LINE_INPUT | windows.ENABLE_ECHO_INPUT
}

var SetRaw TermiosOperation = func(t *Termios) {
	t.InMode &^= windows.ENABLE_LINE_INPUT | windows.ENABLE_ECHO_INPUT | windows.ENABLE_PROCESSED_INPUT | windows.ENABLE_MOUSE_INPUT | windows.ENABLE_QUICK_EDIT_MODE
	t.InMode |= windows.ENABLE_VIRTUAL_TERMINAL_INPUT | windows.ENABLE_WINDOW_INPUT | windows.ENABLE_EXTENDED_FLAGS
	// As without OPOST, a newline does not return the cursor
	t.OutMode |= windows.ENABLE_PROCESSED_OUTPUT | windows.ENABLE_VIRTUAL_TERMINAL_PROCESSING | windows.DISABLE_NEWLINE_AUTO_RETURN
	t.ReadTimeout = 0
}

var SetNoEcho TermiosOperation = func(t *Termios) {
	t.InMode &^= windows.ENABLE_ECHO_INPUT
}

var SetReadPassword TermiosOperation = func(t *Termios) {
	t.InMode &^= windows.ENABLE_ECHO_INPUT | windows.ENABLE_LINE_INPUT
	// Ctrl+C interrupts, as with ISIG
	t.InMode |= windows.ENABLE_PROCESSED_INPUT | windows.ENABLE_VIRTUAL_TERMINAL_INPUT
	t.ReadTimeout = 0
}

func open_console(name string, write bool) (*os.File, error) {
	wname, err := windows.UTF16PtrFromString(name)
	if err != nil {
		return nil, err
	}
	h, err := windows.CreateFile(wname, windows.GENERIC_READ|windows.GENERIC_WRITE, windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE, nil, windows.OPEN_EXISTING, 0, 0)
	if err != nil {
		return nil, &os.PathError{Op: "open", Path: name, Err: err}
	}
	return os.NewFile(uintptr(h), name), nil
}

// OpenTerm opens the console, whatever the name, Windows has no other terminals
func OpenTerm(name string, operations ...TermiosOperation) (self *Term, err error) {
	in, err := open_console("CONIN$", false)
	if err != nil {
		return nil, err
	}
	out, err := open_console("CONOUT$", true)
	if err != nil {
		in.Close()
		return nil, err
	}
	self = &Term{os_file: out, in: in}
	// Writes are UTF-8 bytes, given to the console as they are, which is
	// several times faster than the WriteConsoleW() of os.File, which
	// converts them to UTF-16, a character at a time, for the console to
	// convert them back to UTF-8 for the terminal
	if cp, cerr := windows.GetConsoleOutputCP(); cerr == nil && cp != cp_utf8 && windows.SetConsoleOutputCP(cp_utf8) == nil {
		self.original_output_cp = cp
	}
	if err = self.Tcgetattr(&self.current); err != nil {
		self.Close()
		return nil, err
	}
	if err = self.ApplyOperations(TCSANOW, operations...); err != nil {
		self.Close()
		return nil, err
	}
	return self, nil
}

func OpenControllingTerm(operations ...TermiosOperation) (self *Term, err error) {
	return OpenTerm(Ctermid(), operations...)
}

// WrapTerm opens the console as OpenTerm() does, fd only names it
func WrapTerm(fd int, name string, operations ...TermiosOperation) (self *Term, err error) {
	return OpenTerm(name, operations...)
}

// Fd is the handle of the output of the console
func (self *Term) Fd() int {
	if self.os_file == nil {
		return -1
	}
	return int(self.os_file.Fd())
}

// InputHandle is the handle of the input of the console, which is signaled when there are input events
func (self *Term) InputHandle() windows.Handle {
	if self.in == nil {
		return windows.InvalidHandle
	}
	return windows.Handle(self.in.Fd())
}

func (self *Term) write(b []byte) (int, error) {
	if self.os_file == nil {
		return 0, os.ErrClosed
	}
	var n uint32
	// Large writes are split, as the console rejects them
	err := windows.WriteFile(windows.Handle(self.os_file.Fd()), b[:min(len(b), 1<<20)], &n, nil)
	return int(n), err
}

func (self *Term) Close() error {
	if self.os_file == nil {
		return nil
	}
	if self.original_output_cp != 0 {
		_ = windows.SetConsoleOutputCP(self.original_output_cp)
	}
	err := self.os_file.Close()
	if ierr := self.in.Close(); err == nil {
		err = ierr
	}
	self.os_file, self.in = nil, nil
	return err
}

func (self *Term) WasEchoOnOriginally() bool {
	if len(self.states) > 0 {
		return self.states[0].InMode&windows.ENABLE_ECHO_INPUT != 0
	}
	return false
}

func (self *Term) Tcgetattr(ans *Termios) error {
	if err := windows.GetConsoleMode(self.InputHandle(), &ans.InMode); err != nil {
		return fmt.Errorf("GetConsoleMode() of the console input failed with error: %w", err)
	}
	if err := windows.GetConsoleMode(windows.Handle(self.Fd()), &ans.OutMode); err != nil {
		return fmt.Errorf("GetConsoleMode() of the console output failed with error: %w", err)
	}
	ans.ReadTimeout = self.current.ReadTimeout
	return nil
}

// Tcsetattr sets the modes of the console, when is ignored, as consoles
// process input and output in order. TCSAFLUSH discards pending input.
func (self *Term) Tcsetattr(when uintptr, ans *Termios) error {
	if when == TCSAFLUSH {
		_ = windows.FlushConsoleInputBuffer(self.InputHandle())
		self.pending = nil
	}
	if err := windows.SetConsoleMode(self.InputHandle(), ans.InMode); err != nil {
		return fmt.Errorf("SetConsoleMode() of the console input failed with error: %w", err)
	}
	if err := windows.SetConsoleMode(windows.Handle(self.Fd()), ans.OutMode); err != nil {
		return fmt.Errorf("SetConsoleMode() of the console output failed with error: %w", err)
	}
	self.current = *ans
	return nil
}

func (self *Term) set_termios_attrs(when uintptr, modify func(*Termios)) (err error) {
	var state Termios
	if err = self.Tcgetattr(&state); err != nil {
		return
	}
	new_state := state
	modify(&new_state)
	if err = self.Tcsetattr(when, &new_state); err == nil {
		self.states = append(self.states, state)
	}
	return
}

func (self *Term) ApplyOperations(when uintptr, operations ...TermiosOperation) (err error) {
	if len(operations) == 0 {
		return
	}
	return self.set_termios_attrs(when, func(t *Termios) {
		for _, op := range operations {
			op(t)
		}
	})
}

func (self *Term) PopStateWhen(when uintptr) (err error) {
	if len(self.states) == 0 {
		return nil
	}
	idx := len(self.states) - 1
	if err = self.Tcsetattr(when, &self.states[idx]); err == nil {
		self.states = self.states[:idx]
	}
	return
}

func (self *Term) PopState() error {
	return self.PopStateWhen(TCSAFLUSH)
}

func (self *Term) RestoreWhen(when uintptr) (err error) {
	if len(self.states) == 0 {
		return nil
	}
	self.states = self.states[:1]
	return self.PopStateWhen(when)
}

func (self *Term) Restore() error {
	return self.RestoreWhen(TCSAFLUSH)
}

func (self *Term) Suspend() (resume func() error, err error) {
	var state Termios
	if err = self.Tcgetattr(&state); err != nil {
		return nil, err
	}
	if len(self.states) > 0 {
		if err := self.Tcsetattr(TCSANOW, &self.states[0]); err != nil {
			return nil, err
		}
	}
	return func() error { return self.Tcsetattr(TCSANOW, &state) }, nil
}

// INPUT_RECORD, not in golang.org/x/sys/windows
type input_record struct {
	EventType uint16
	_         uint16
	Event     [16]byte
}

type key_event_record struct {
	KeyDown         int32
	RepeatCount     uint16
	VirtualKeyCode  uint16
	VirtualScanCode uint16
	UnicodeChar     uint16
	ControlKeyState uint32
}

var procReadConsoleInputW = windows.NewLazySystemDLL("kernel32.dll").NewProc("ReadConsoleInputW")

// read_input_records reads the pending input events of the console, without
// blocking if there are any, and adds the characters they produce to
// self.pending.
func (self *Term) read_input_records() error {
	var records [128]input_record
	var n uint32
	if r, _, err := procReadConsoleInputW.Call(uintptr(self.InputHandle()), uintptr(unsafe.Pointer(&records[0])), uintptr(len(records)), uintptr(unsafe.Pointer(&n))); r == 0 {
		return fmt.Errorf("ReadConsoleInput() failed with error: %w", err)
	}
	units := make([]uint16, 0, n)
	resized := false
	for _, rec := range records[:n] {
		switch rec.EventType {
		case windows.KEY_EVENT:
			k := (*key_event_record)(unsafe.Pointer(&rec.Event[0]))
			if k.KeyDown != 0 && k.UnicodeChar != 0 {
				for range max(1, k.RepeatCount) {
					units = append(units, k.UnicodeChar)
				}
			}
		case windows.WINDOW_BUFFER_SIZE_EVENT:
			resized = true
		}
	}
	if len(units) > 0 {
		for _, r := range utf16.Decode(units) {
			self.pending = utf8.AppendRune(self.pending, r)
		}
	}
	if resized && self.OnResize != nil {
		self.OnResize()
	}
	return nil
}

// The input that query_pixel_size() read that was not its responses, such as
// the responses to the queries of the program, which the next read returns
var pushed_back struct {
	sync.Mutex
	data []byte
}

// pushed_back_event is signaled while there is pushed back input, so that a
// reader that is already waiting gets it
var pushed_back_event = sync.OnceValue(func() windows.Handle {
	h, err := windows.CreateEvent(nil, 1, 0, nil)
	if err != nil {
		return 0
	}
	return h
})

func push_back_input(data []byte) {
	if len(data) == 0 {
		return
	}
	pushed_back.Lock()
	defer pushed_back.Unlock()
	pushed_back.data = append(pushed_back.data, data...)
	if h := pushed_back_event(); h != 0 {
		_ = windows.SetEvent(h)
	}
}

func take_pushed_back_input() (ans []byte) {
	pushed_back.Lock()
	defer pushed_back.Unlock()
	ans, pushed_back.data = pushed_back.data, nil
	if h := pushed_back_event(); h != 0 {
		_ = windows.ResetEvent(h)
	}
	return
}

// WaitForInput waits until there are characters to read, cancel is signaled,
// or the timeout, negative for none, expires. Returns whether there are characters.
func (self *Term) WaitForInput(cancel windows.Handle, timeout time.Duration) (bool, error) {
	active_readers.Add(1)
	defer active_readers.Add(-1)
	var deadline time.Time
	if timeout >= 0 {
		deadline = time.Now().Add(timeout)
	}
	handles := []windows.Handle{self.InputHandle()}
	if h := pushed_back_event(); h != 0 {
		handles = append(handles, h)
	}
	if cancel != 0 {
		handles = append(handles, cancel)
	}
	for len(self.pending) == 0 {
		if d := take_pushed_back_input(); len(d) > 0 {
			self.pending = append(self.pending, d...)
			break
		}
		wait := uint32(windows.INFINITE)
		if timeout >= 0 {
			wait = uint32(max(0, time.Until(deadline).Milliseconds()))
		}
		event, err := windows.WaitForMultipleObjects(handles, false, wait)
		if err != nil {
			return false, fmt.Errorf("WaitForMultipleObjects() failed with error: %w", err)
		}
		switch {
		case event == windows.WAIT_OBJECT_0:
			if err = self.read_input_records(); err != nil {
				return false, err
			}
		case event == uint32(windows.WAIT_TIMEOUT):
			return false, nil
		case cancel != 0 && event == windows.WAIT_OBJECT_0+uint32(len(handles)-1):
			return false, nil
		default: // pushed back input, taken above
		}
	}
	return true, nil
}

func (self *Term) take_pending(b []byte) int {
	n := copy(b, self.pending)
	self.pending = self.pending[n:]
	return n
}

func (self *Term) ReadWithTimeout(b []byte, d time.Duration) (n int, err error) {
	ready, err := self.WaitForInput(0, d)
	if err != nil {
		return 0, err
	}
	if !ready {
		return 0, os.ErrDeadlineExceeded
	}
	return self.take_pending(b), nil
}

func (self *Term) Read(b []byte) (n int, err error) {
	if len(self.pending) > 0 {
		return self.take_pending(b), nil
	}
	if self.current.InMode&windows.ENABLE_LINE_INPUT != 0 {
		// Line mode, the console does the editing and echoing
		return self.in.Read(b)
	}
	timeout := time.Duration(-1)
	if self.current.ReadTimeout > 0 {
		timeout = self.current.ReadTimeout
	}
	ready, err := self.WaitForInput(0, timeout)
	if err != nil || !ready {
		return 0, err
	}
	return self.take_pending(b), nil
}

// The number of goroutines waiting for input, which would get the responses to queries
var active_readers atomic.Int32

var pixel_size_response = sync.OnceValue(func() *regexp.Regexp { return regexp.MustCompile("\x1b\\[4;(\\d+);(\\d+)t") })
var da1_response = sync.OnceValue(func() *regexp.Regexp { return regexp.MustCompile("\x1b\\[\\?[0-9;:]*c") })

// query_pixel_size asks the terminal for the size of its text area in pixels
// with CSI 14 t, as the console does not know it. Primary device attributes,
// which all terminals answer, are asked for after it, so as not to wait for
// terminals that do not answer. Nothing is asked when input is being read,
// that would get the response.
func query_pixel_size() (width, height int, ok bool) {
	if active_readers.Load() > 0 {
		return
	}
	term, err := OpenTerm(Ctermid(), SetRaw)
	if err != nil {
		return
	}
	defer term.RestoreAndClose()
	if err = term.WriteAllString("\x1b[14t\x1b[c"); err != nil {
		return
	}
	deadline := time.Now().Add(2 * time.Second)
	var received []byte
	buf := make([]byte, 256)
	for !da1_response().Match(received) {
		if ready, err := term.WaitForInput(0, max(0, time.Until(deadline))); err != nil || !ready {
			break
		}
		received = append(received, buf[:term.take_pending(buf)]...)
	}
	if loc := pixel_size_response().FindSubmatchIndex(received); loc != nil {
		height, _ = strconv.Atoi(string(received[loc[2]:loc[3]]))
		width, _ = strconv.Atoi(string(received[loc[4]:loc[5]]))
		ok = width > 0 && height > 0
		received = append(received[:loc[0]:loc[0]], received[loc[1]:]...)
	}
	if loc := da1_response().FindIndex(received); loc != nil {
		received = append(received[:loc[0]:loc[0]], received[loc[1]:]...)
	}
	// Anything else is input for the program, such as the responses to its
	// own queries, which arrived while the console was read here
	push_back_input(received)
	return
}

func GetSize(fd int) (*Winsize, error) {
	var info windows.ConsoleScreenBufferInfo
	if err := windows.GetConsoleScreenBufferInfo(windows.Handle(fd), &info); err != nil {
		return nil, fmt.Errorf("GetConsoleScreenBufferInfo() failed with error: %w", err)
	}
	w := info.Window
	ans := &Winsize{Row: uint16(w.Bottom - w.Top + 1), Col: uint16(w.Right - w.Left + 1)}
	if width, height, ok := query_pixel_size(); ok {
		ans.Xpixel, ans.Ypixel = uint16(width), uint16(height)
	}
	return ans, nil
}

func (self *Term) GetSize() (*Winsize, error) {
	return GetSize(self.Fd())
}

// Ctermid is the name of the console
func Ctermid() string { return "CONIN$" }
