package utils

import (
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"testing"
)

func TestQuoteForBatchFile(t *testing.T) {
	// kitty.com prints the arguments, as parsed by the C runtime, which
	// Rust's quoting is for, Go parses "" in quotes differently
	kitty := os.Getenv("KITTY_PATH_TO_KITTY_EXE")
	if kitty == "" {
		t.Skip("KITTY_PATH_TO_KITTY_EXE is not set")
	}
	kitty = filepath.Join(filepath.Dir(kitty), "kitty.com")
	tdir := t.TempDir()
	pwned := filepath.Join(tdir, "pwned")
	// A batch file that passes its arguments on, as the code.cmd of VS Code does
	script := filepath.Join(tdir, "show args.CMD")
	err := os.WriteFile(script, fmt.Appendf(nil, "@\"%s\" +runpy \"import sys, json; print(json.dumps(sys.argv[1:]))\" %%*\r\n", kitty), 0o600)
	if err != nil {
		t.Fatal(err)
	}
	args := []string{
		"plain", "two words", "", "x&echo.>" + pwned, `"&echo.>` + pwned, "x|echo.>" + pwned, "^&echo.>" + pwned,
		"<" + pwned, "%PATH%", "%%cd%%", "!PATH!", `trailing\`, `C:\dir with space\`, `back\"slash`, `"quoted"`, "é😀",
	}
	c := exec.Command(script, args...)
	if err = QuoteForBatchFile(c); err != nil {
		t.Fatal(err)
	}
	if filepath.Base(c.Path) != "cmd.exe" {
		t.Fatalf("not run with cmd.exe: %s", c.Path)
	}
	out, err := c.Output()
	if err != nil {
		t.Fatalf("%s failed with error: %s and output: %s", c.SysProcAttr.CmdLine, err, out)
	}
	if _, err = os.Stat(pwned); err == nil {
		t.Fatalf("a command was injected with: %s", c.SysProcAttr.CmdLine)
	}
	var got []string
	if err = json.Unmarshal(out, &got); err != nil {
		t.Fatalf("%s: %s", err, out)
	}
	if !slices.Equal(got, args) {
		t.Fatalf("arguments changed:\n%#v\n%#v", got, args)
	}
	c = exec.Command(script, "a\nb")
	if QuoteForBatchFile(c) == nil {
		t.Fatal("a line break was accepted")
	}
	c = exec.Command(`C:\x\prog.exe`, "a&b")
	if err = QuoteForBatchFile(c); err != nil || c.SysProcAttr != nil {
		t.Fatal("a program that is not a batch file was changed")
	}
}
