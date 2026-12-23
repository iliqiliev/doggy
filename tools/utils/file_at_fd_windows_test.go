package utils

import (
	"testing"

	"golang.org/x/sys/windows"
)

func TestSymlinkOfTypeAt(t *testing.T) {
	d := openTestDir(t, t.TempDir())
	// The targets do not exist, so only the type says which kind of link to make
	for _, x := range []struct {
		name     string
		tt       int
		dir_link bool
	}{{"dir", 2, true}, {"file", 1, false}, {"unknown", 0, false}} {
		if err := SymlinkOfTypeAt(d, x.name, "missing/target", x.tt); err != nil {
			t.Fatal(err)
		}
		st, err := LstatAt(d, x.name)
		if err != nil {
			t.Fatal(err)
		}
		ws := st.Sys().(*WindowsStat)
		if !is_link_tag(ws.ReparseTag) {
			t.Fatalf("%s is not a link: %v", x.name, st.Mode())
		}
		if is_dir := ws.Attributes&windows.FILE_ATTRIBUTE_DIRECTORY != 0; is_dir != x.dir_link {
			t.Fatalf("%s: link to a directory: %v, expected %v", x.name, is_dir, x.dir_link)
		}
		if target, err := ReadLinkAt(d, x.name); err != nil || target != "missing/target" {
			t.Fatalf("%s: unexpected target: %#v %v", x.name, target, err)
		}
	}
}
