package choose_app

import (
	"image/png"
	"os"
	"path/filepath"
	"testing"

	"github.com/google/go-cmp/cmp"
	"github.com/kovidgoyal/kitty/tools/utils"
)

func TestWindowsRegistryCommands(t *testing.T) {
	texts := func(toks []exec_token) (ans []string) {
		for _, t := range toks {
			ans = append(ans, t.text)
		}
		return
	}
	for cmdline, expected := range map[string][]string{
		`"C:\Program Files\App\app.exe" "%1"`:                 {`C:\Program Files\App\app.exe`, "%f"},
		`"C:\app.exe" -o "%L" %*`:                             {`C:\app.exe`, "-o", "%f"},
		`"C:\app.exe" --url=%1 /id %I`:                        {`C:\app.exe`, "--url=%f", "/id"},
		`"C:\app.exe" 100%`:                                   {`C:\app.exe`, "100%%"},
		`"C:\app.exe"`:                                        {`C:\app.exe`},
		`rundll32.exe "C:\a b\x.dll",ImageView_Fullscreen %1`: {`rundll32.exe`, `C:\a b\x.dll,ImageView_Fullscreen`, "%f"},
	} {
		if diff := cmp.Diff(expected, texts(exec_tokens_for_command(split_command(cmdline)))); diff != "" {
			t.Errorf("%s:\n%s", cmdline, diff)
		}
	}
	// programs with spaces that are not quoted
	dir := filepath.Join(t.TempDir(), "with space")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	exe := filepath.Join(dir, "my app.exe")
	if err := os.WriteFile(exe, nil, 0o755); err != nil {
		t.Fatal(err)
	}
	if diff := cmp.Diff([]string{exe, "%1"}, split_command(exe+" %1")); diff != "" {
		t.Errorf("unquoted program:\n%s", diff)
	}
	if diff := cmp.Diff([]string{exe, "%1"}, split_command(filepath.Join(dir, "my app")+" %1")); diff != "" {
		t.Errorf("unquoted program without extension:\n%s", diff)
	}
	// file URLs of Windows paths
	for path, url := range map[string]string{`C:\a b\c`: "file:///C:/a%20b/c", `\\server\share\x`: "file://server/share/x"} {
		if actual := (Target{Path: path}).as_url(); actual != url {
			t.Errorf("the URL of %s is %s not %s", path, actual, url)
		}
	}
}

// The applications of the registry of the machine, the ones every Windows has
func TestWindowsAppDatabase(t *testing.T) {
	// the other tests use databases of desktop files, see platform_test.go
	orig := app_id_suffix
	app_id_suffix = ""
	defer func() { app_id_suffix = orig }()
	db := LoadAppDatabase()
	notepad := db.AppByID(`Applications\notepad.exe`)
	if notepad == nil {
		t.Fatalf("Notepad not found in the applications: %q", utils.Map(func(e *DesktopEntry) string { return e.ID }, db.apps))
	}
	// applications with a ProgID for every type of file are shown once
	names := utils.NewSet[string]()
	for _, e := range db.AllApps() {
		if names.Has(e.Name) {
			t.Errorf("%s is shown more than once", e.Name)
		}
		names.Add(e.Name)
	}
	cmds, err := notepad.Commands(Target{Path: `C:\x y.txt`})
	if err != nil || len(cmds) != 1 || cmds[0][len(cmds[0])-1] != `C:\x y.txt` {
		t.Fatalf("the commands of Notepad: %#v %v", cmds, err)
	}
	if apps := db.AppsFor("text/plain"); len(apps) == 0 {
		t.Fatalf("no applications for text files")
	}
	if e := db.DefaultAppFor("inode/directory"); e == nil || e.shell_class != "Folder" {
		t.Fatalf("folders are not opened with Explorer: %#v", e)
	}
}

// Opens a folder with File Explorer, run on the desktop with KITTY_TEST_SHELL_OPEN set to the folder
func TestWindowsShellOpen(t *testing.T) {
	folder := os.Getenv("KITTY_TEST_SHELL_OPEN")
	if folder == "" {
		t.Skip("KITTY_TEST_SHELL_OPEN is not set")
	}
	if err := shell_open_with_class("Folder", folder); err != nil {
		t.Fatal(err)
	}
}

func TestWindowsIcons(t *testing.T) {
	for src, expected := range map[string]string{
		`C:\Windows\notepad.exe,0`:              `C:\Windows\notepad.exe`,
		`"C:\Program Files\x\app.exe",-101`:     `C:\Program Files\x\app.exe`,
		`%SystemRoot%\system32\imageres.dll,-3`: ``,
		`C:\x\logo.png`:                         ``,
		`C:\x\name,with,commas.dll`:             `C:\x\name,with,commas.dll`,
	} {
		path, _, ok := parse_icon_resource(src)
		if ok != (expected != "") || path != utils.IfElse(ok, expected, "") {
			t.Errorf("%s: %#v %v", src, path, ok)
		}
	}
	notepad := filepath.Join(os.Getenv("SystemRoot"), "system32", "notepad.exe")
	out := filepath.Join(t.TempDir(), "icon.png")
	if err := render_app_bundle_icon(notepad+",0", out, 48); err != nil {
		t.Fatal(err)
	}
	f, err := os.Open(out)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	img, err := png.Decode(f)
	if err != nil {
		t.Fatal(err)
	}
	if b := img.Bounds(); b.Dx() != 48 || b.Dy() != 48 {
		t.Fatalf("the icon is %v", b)
	}
	opaque, transparent := 0, 0
	for y := range 48 {
		for x := range 48 {
			if _, _, _, a := img.At(x, y).RGBA(); a == 0xffff {
				opaque++
			} else if a == 0 {
				transparent++
			}
		}
	}
	if opaque == 0 || transparent == 0 {
		t.Fatalf("the icon has %d opaque and %d transparent pixels", opaque, transparent)
	}
}
