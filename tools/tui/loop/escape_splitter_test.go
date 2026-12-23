package loop

import (
	"testing"
)

func TestEscapeSplitter(t *testing.T) {
	type step struct{ in, out string }
	for _, steps := range [][]step{
		{{"plain text", "plain text"}},
		{{"a\x1b]5113;id=1;", "a"}, {"ac=finish", ""}, {"\x1b\\b", "\x1b]5113;id=1;ac=finish\x1b\\b"}},
		{{"\x1b]52;c;", ""}, {"aGVsbG8=", ""}, {"\x07x", "\x1b]52;c;aGVsbG8=\x07x"}},
		{{"\x1b", ""}, {"[", ""}, {"1;2", ""}, {"Hz", "\x1b[1;2Hz"}},
		{{"\x1b(", ""}, {"B", "\x1b(B"}},
		{{"\x1b7x\x1b8", "\x1b7x\x1b8"}},
		{{"\x1bP+q544e\x1b", ""}, {"\\", "\x1bP+q544e\x1b\\"}},
		// BEL does not end a DCS
		{{"\x1bPa\x07b", ""}, {"\x1b\\", "\x1bPa\x07b\x1b\\"}},
		// an escape code ends an unfinished string
		{{"\x1b]0;t\x1b[m", "\x1b]0;t\x1b[m"}},
	} {
		s := escape_splitter{}
		for i, st := range steps {
			if got := string(s.feed([]byte(st.in))); got != st.out {
				t.Fatalf("Step %d of %q: got %q, wanted %q", i, steps, got, st.out)
			}
		}
	}
	s := escape_splitter{}
	s.feed([]byte("a\x1b]0;tit"))
	if r := string(s.remaining()); r != "\x1b]0;tit" {
		t.Fatalf("remaining: %q", r)
	}
	if got := string(s.feed([]byte("x"))); got != "x" {
		t.Fatalf("after remaining: %q", got)
	}
}
