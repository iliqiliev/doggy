// License: GPLv3 Copyright: 2023, Kovid Goyal, <kovid at kovidgoyal.net>

package shell_integration

import (
	"bytes"
	"fmt"
	"github.com/kovidgoyal/kitty"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

var _ = fmt.Print

func TestExtractShellIntegration(t *testing.T) {
	tdir := t.TempDir()
	if err := extract_shell_integration_for("zsh", tdir); err != nil {
		t.Fatal(err)
	}
	kzsh := filepath.Join(tdir, "shell-integration", "zsh", "kitty.zsh")
	if _, err := os.Stat(kzsh); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(tdir, "shell-integration", "zsh", "completions", "_kitty")); err != nil {
		t.Fatal(err)
	}
	orig, err := os.ReadFile(kzsh)
	if err != nil {
		t.Fatal(err)
	}
	_ = os.WriteFile(kzsh, []byte("changed"), 0o644)
	if err := extract_shell_integration_for("zsh", tdir); err != nil {
		t.Fatal(err)
	}
	changed, err := os.ReadFile(kzsh)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(changed, orig) {
		t.Fatalf("Failed to update shell integration file")
	}

	if err = extract_terminfo(tdir); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(tdir, "terminfo", "78", kitty.DefaultTermName)); err != nil {
		t.Fatal(err)
	}
	TerminfoData()
}

func TestBashSysStartupFilesScan(t *testing.T) {
	type res struct {
		profile, bashrc string
		found           bool
	}
	for data, expected := range map[string]res{
		"\x00/etc/bash.bash_logout\x00/etc/bash.bashrc\x00~/.bashrc\x00/etc/profile\x00~/.bash_profile\x00": {"/etc/profile", "/etc/bash.bashrc", true},
		"xx\x01/usr/share/defaults/etc/profile\x00/usr/share/defaults/etc/bashrc\x00":                       {"/usr/share/defaults/etc/profile", "/usr/share/defaults/etc/bashrc", true},
		"\x00/etc/profile\x00/etc/skel/.bashrc\x00":                                                         {"/etc/profile", "", true},
		"\x00/etc/bash/bashrc\x00use /etc/profile\x00/etc/profile.d\x00":                                    {"", "", false},
		"": {"", "", false},
	} {
		var actual res
		actual.profile, actual.bashrc, actual.found = bash_sys_startup_files_from_binary_data([]byte(data))
		if actual != expected {
			t.Fatalf("Scanning %#v gave %#v instead of %#v", data, actual, expected)
		}
	}
}

func TestBrushArgs(t *testing.T) {
	rc := filepath.Join("ksi", "kitty.bash")
	check := func(argv, expected []string, inject, rcfile string) {
		t.Helper()
		got, env, err := brush_setup_func("ksi", slices.Clone(argv), map[string]string{})
		if err != nil {
			t.Fatal(err)
		}
		if expected == nil {
			if _, found := env["KITTY_BASH_INJECT"]; found || !slices.Equal(got, argv) {
				t.Fatalf("brush must not be set up for: %v got: %v %v", argv, got, env)
			}
			return
		}
		if !slices.Equal(got, expected) || env["KITTY_BASH_INJECT"] != inject || env["KITTY_BASH_RCFILE"] != rcfile {
			t.Fatalf("for: %v got: %v %v", argv, got, env)
		}
	}
	check([]string{"brush"}, []string{"brush", "--rcfile", rc}, "1 brush", "")
	check([]string{"brush.exe", "--rcfile", "x/rc", "-i"}, []string{"brush.exe", "--rcfile", rc, "-i"}, "1 brush", "x/rc")
	check([]string{"brush", "--init-file=x/rc"}, []string{"brush", "--rcfile", rc}, "1 brush", "x/rc")
	check([]string{"brush", "--norc", "-o", "vi"}, []string{"brush", "--rcfile", rc, "-o", "vi"}, "1 brush no-rc", "")
	check([]string{"brush", "--config", "c.toml", "-x"}, []string{"brush", "--rcfile", rc, "--config", "c.toml", "-x"}, "1 brush", "")
	check([]string{"brush", "-i", "script.sh"}, []string{"brush", "--rcfile", rc, "-i", "script.sh"}, "1 brush", "")
	for _, argv := range [][]string{{"brush", "-c", "echo"}, {"brush", "-l"}, {"brush", "--login"}, {"-brush"}, {"brush", "--sh"},
		{"brush", "script.sh"}, {"brush", "--", "script.sh"}, {"brush", "-o", "x", "script.sh"}, {"brush", "--rcfile"}} {
		check(argv, nil, "", "")
	}
}
