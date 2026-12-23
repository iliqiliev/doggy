package loop

// escape_splitter splits output so that no escape code is written in two
// writes. On Windows the console may write escape codes of its own between two
// writes, such as to ask for the position of the cursor, which would end an
// escape code that was written in parts. Used on Windows only.
type escape_splitter struct {
	state     escape_splitter_state
	is_osc    bool
	pending   []byte
	scanned   int // the number of bytes of pending whose state is known
	safe_upto int // the bytes of pending before this are not in an escape code
}

type escape_splitter_state uint8

const (
	splitter_normal escape_splitter_state = iota
	splitter_esc
	splitter_csi
	splitter_string // OSC, DCS, APC, PM or SOS
	splitter_string_esc
)

func (self *escape_splitter) next_state(b byte) escape_splitter_state {
	switch self.state {
	case splitter_normal:
		if b == 0x1b {
			return splitter_esc
		}
		return splitter_normal
	case splitter_esc:
		switch {
		case b == '[':
			return splitter_csi
		case b == ']' || b == 'P' || b == '_' || b == '^' || b == 'X':
			self.is_osc = b == ']'
			return splitter_string
		case b >= 0x20 && b <= 0x2f: // an intermediate, such as in ESC ( B
			return splitter_esc
		}
		return splitter_normal
	case splitter_csi:
		if b >= 0x40 && b <= 0x7e {
			return splitter_normal
		}
		return splitter_csi
	case splitter_string:
		switch {
		case b == 0x1b:
			return splitter_string_esc
		case b == 0x07 && self.is_osc:
			return splitter_normal
		}
		return splitter_string
	case splitter_string_esc:
		if b == '\\' {
			return splitter_normal
		}
		// Another escape code, which ends the string
		self.state = splitter_esc
		return self.next_state(b)
	}
	return splitter_normal
}

// feed adds data and returns the output that can be written: all but an
// unfinished escape code at its end. The returned slice is valid until the
// next call.
func (self *escape_splitter) feed(data []byte) []byte {
	if self.safe_upto > 0 {
		self.pending = append(self.pending[:0], self.pending[self.safe_upto:]...)
		self.scanned -= self.safe_upto
		self.safe_upto = 0
	}
	self.pending = append(self.pending, data...)
	for ; self.scanned < len(self.pending); self.scanned++ {
		self.state = self.next_state(self.pending[self.scanned])
		if self.state == splitter_normal {
			self.safe_upto = self.scanned + 1
		}
	}
	return self.pending[:self.safe_upto]
}

// remaining returns the unfinished escape code, when no more output will come.
func (self *escape_splitter) remaining() []byte {
	ans := self.pending[self.safe_upto:]
	self.pending, self.scanned, self.safe_upto, self.state = nil, 0, 0, splitter_normal
	return ans
}
