package choose_files

import (
	"path/filepath"
	"testing"
)

func TestDisplayPathWindows(t *testing.T) {
	for path, expected := range map[string]string{
		`C:\Users\a b\x.txt`: "C:/Users/a b/x.txt",
		`dir\file`:           "dir/file",
		`\\server\share\x`:   "//server/share/x",
		`\\?\C:\long\path`:   `\\?\C:\long\path`,
	} {
		if actual := display_path(path); actual != expected {
			t.Fatalf("display_path(%q) = %q, not %q", path, actual, expected)
		}
	}
	original_cwd := default_cwd
	default_cwd = t.TempDir()
	t.Cleanup(func() { default_cwd = original_cwd })
	if actual := for_shell_relative(filepath.Join(default_cwd, "sub", "x.txt")); actual != "sub/x.txt" {
		t.Fatalf("Shell-relative output has the wrong separators: %q", actual)
	}
}
