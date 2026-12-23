package ssh

import (
	"io/fs"
	"os"
	"path/filepath"
	"testing"
)

func TestSSHPosixPermissionsWindows(t *testing.T) {
	tdir := t.TempDir()
	for _, tc := range []struct {
		name, data string
		read_only  bool
		expected   fs.FileMode
	}{
		{"plain", "data", false, 0o644},
		{"script", "#!/bin/sh\n", false, 0o755},
		{"readonly", "data", true, 0o444},
		{"readonly-script", "#!/bin/sh\n", true, 0o555},
	} {
		p := filepath.Join(tdir, tc.name)
		if err := os.WriteFile(p, []byte(tc.data), 0o644); err != nil {
			t.Fatal(err)
		}
		if tc.read_only {
			if err := os.Chmod(p, 0o444); err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { _ = os.Chmod(p, 0o644) })
		}
		st, err := os.Stat(p)
		if err != nil {
			t.Fatal(err)
		}
		if actual := posix_permissions(st, []byte(tc.data)); actual != tc.expected {
			t.Errorf("%s: %04o != %04o", tc.name, actual, tc.expected)
		}
	}
	if st, err := os.Stat(tdir); err != nil {
		t.Fatal(err)
	} else if actual := posix_permissions(st, nil); actual != 0o755 {
		t.Errorf("directory: %04o != 0755", actual)
	}
}
