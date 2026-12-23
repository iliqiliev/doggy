package choose_app

import (
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"unsafe"

	"github.com/kovidgoyal/kitty/tools/utils"
	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/registry"
)

var _ = fmt.Print

// Applications are identified by the programmatic identifiers (ProgIDs) of
// the registry, such as txtfile, Applications\notepad.exe or the AppX...
// ProgIDs of packaged applications. The applications for types of files are
// the ones the Open with menu of Explorer shows, looked up when needed.
var app_id_suffix = ""

// Almost every type of file has a default application on Windows, so using
// it without asking would make this kitten equivalent to start
func set_platform_defaults(cfg *Config) {
	cfg.Use_system_defaults = false
}

// The MIME type used for extensions with no MIME type, so that applications
// are remembered for the exact type of file
const extension_mime_prefix = "x-windows-extension/"

// The extensions of the MIME types of files seen so far, used to look up the
// applications for the exact type of file
var extension_for_mime = struct {
	sync.Mutex
	m map[string]string
}{m: map[string]string{}}

func is_generic_mime_type(mime string) bool {
	switch mime {
	case "application/octet-stream", "inode/executable":
		return true
	}
	return false
}

// platform_mime_type_for_path returns the MIME type of the file, or for
// files whose type has no MIME type, one of the form
// x-windows-extension/.ext, as Windows associates applications with
// extensions
func platform_mime_type_for_path(path string) string {
	mime := mime_type_for_path(path)
	if mime == "inode/directory" {
		return mime
	}
	ext := strings.ToLower(filepath.Ext(path))
	if ext == "" {
		return mime
	}
	if is_generic_mime_type(mime) {
		return extension_mime_prefix + ext
	}
	extension_for_mime.Lock()
	extension_for_mime.m[mime] = ext
	extension_for_mime.Unlock()
	return mime
}

// The extension of files of the MIME type, from the files seen so far, or
// the MIME database of the registry
func extension_of(mime string) string {
	if ext, found := strings.CutPrefix(mime, extension_mime_prefix); found {
		return ext
	}
	extension_for_mime.Lock()
	ext, found := extension_for_mime.m[mime]
	extension_for_mime.Unlock()
	if found {
		return ext
	}
	ext, _ = reg_string(registry.CLASSES_ROOT, `MIME\Database\Content Type\`+mime, "Extension")
	return strings.ToLower(ext)
}

// reg_string reads a string value, with the environment variables in values
// of type REG_EXPAND_SZ expanded
func reg_string(root registry.Key, path, name string) (string, error) {
	k, err := registry.OpenKey(root, path, registry.QUERY_VALUE)
	if err != nil {
		return "", err
	}
	defer k.Close()
	val, typ, err := k.GetStringValue(name)
	if err != nil {
		return "", err
	}
	if typ == registry.EXPAND_SZ {
		if x, err := registry.ExpandString(val); err == nil {
			val = x
		}
	}
	return val, nil
}

func reg_has_value(root registry.Key, path, name string) bool {
	k, err := registry.OpenKey(root, path, registry.QUERY_VALUE)
	if err != nil {
		return false
	}
	defer k.Close()
	_, _, err = k.GetValue(name, nil)
	return err == nil
}

func reg_value_names(root registry.Key, path string) []string {
	k, err := registry.OpenKey(root, path, registry.QUERY_VALUE)
	if err != nil {
		return nil
	}
	defer k.Close()
	ans, _ := k.ReadValueNames(-1)
	return ans
}

func reg_subkey_names(root registry.Key, path string) []string {
	k, err := registry.OpenKey(root, path, registry.ENUMERATE_SUB_KEYS)
	if err != nil {
		return nil
	}
	defer k.Close()
	ans, _ := k.ReadSubKeyNames(-1)
	return ans
}

var procSHLoadIndirectString = windows.NewLazySystemDLL("shlwapi.dll").NewProc("SHLoadIndirectString")

// load_indirect_string resolves names of the form @file,-id or
// @{package?ms-resource://...}, which applications register to be localized
func load_indirect_string(s string) string {
	if !strings.HasPrefix(s, "@") {
		return s
	}
	src, err := windows.UTF16PtrFromString(s)
	if err != nil {
		return ""
	}
	buf := make([]uint16, 1024)
	if r, _, _ := procSHLoadIndirectString.Call(uintptr(unsafe.Pointer(src)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)), 0); r != 0 {
		return ""
	}
	return windows.UTF16ToString(buf)
}

// file_description returns the description in the version resource of the
// executable, which is the name Explorer shows for applications
func file_description(exe string) string {
	size, err := windows.GetFileVersionInfoSize(exe, nil)
	if err != nil || size == 0 {
		return ""
	}
	data := make([]byte, size)
	if err = windows.GetFileVersionInfo(exe, 0, size, unsafe.Pointer(&data[0])); err != nil {
		return ""
	}
	var langs *[2]uint16
	var n uint32
	candidates := []string{}
	if windows.VerQueryValue(unsafe.Pointer(&data[0]), `\VarFileInfo\Translation`, unsafe.Pointer(&langs), &n) == nil && n >= 4 {
		candidates = append(candidates, fmt.Sprintf("%04x%04x", langs[0], langs[1]))
	}
	// US English in Unicode, and in the Windows code page
	candidates = append(candidates, "040904b0", "040904e4")
	for _, lang := range candidates {
		var p *uint16
		if windows.VerQueryValue(unsafe.Pointer(&data[0]), `\StringFileInfo\`+lang+`\FileDescription`, unsafe.Pointer(&p), &n) == nil && n > 0 {
			if ans := strings.TrimSpace(windows.UTF16PtrToString(p)); ans != "" {
				return ans
			}
		}
	}
	return ""
}

// split_command splits a command line of the registry into its program and
// arguments. Programs with spaces in their paths are not always quoted, for
// such command lines, as CreateProcess does, the longest existing program
// made of the leading arguments is used.
func split_command(cmdline string) []string {
	args, err := windows.DecomposeCommandLine(cmdline)
	if err != nil || len(args) == 0 {
		return nil
	}
	if strings.HasPrefix(strings.TrimSpace(cmdline), `"`) {
		return args
	}
	for i := len(args); i > 1; i-- {
		program := strings.Join(args[:i], " ")
		for _, candidate := range []string{program, program + ".exe"} {
			if s, err := os.Stat(candidate); err == nil && !s.IsDir() {
				return append([]string{candidate}, args[i:]...)
			}
		}
	}
	return args
}

// exec_tokens_for_command converts the placeholders of a command line of the
// registry into field codes: %1, %L and %V are the file or URL, the others,
// such as %* and %I, are removed
func exec_tokens_for_command(args []string) (ans []exec_token) {
	for _, arg := range args {
		var b strings.Builder
		for i := 0; i < len(arg); i++ {
			if arg[i] != '%' || i+1 >= len(arg) {
				if arg[i] == '%' {
					b.WriteString("%%")
				} else {
					b.WriteByte(arg[i])
				}
				continue
			}
			switch c := arg[i+1]; c {
			case '1', 'l', 'L', 'v', 'V':
				b.WriteString("%f")
				i++
			case '*', 'i', 'I', 'd', 'D', 's', 'S', 'h', 'H', 'w', 'W', '0', '2', '3', '4', '5', '6', '7', '8', '9':
				i++
			default:
				// a literal % such as in %SystemRoot% when it is not set
				b.WriteString("%%")
			}
		}
		if text := b.String(); text != "" || arg == "" {
			ans = append(ans, exec_token{text: text})
		}
	}
	return
}

// windows_apps finds and tracks the applications of ProgIDs
type windows_apps struct {
	db *AppDatabase
	// map of lowercase ProgID to its application, nil for ProgIDs that are not applications
	by_progid map[string]*DesktopEntry
	// map of lowercase ProgID to the name of the application it belongs to,
	// from the Default apps settings
	registered_names map[string]string
	// map of lowercase extension or scheme to the ProgIDs of the registered applications
	registered_progids map[string][]string
	// the ProgIDs the registered applications use for files, in order
	registered_file_progids []string
	// the programs of the applications shown, so that applications with a
	// ProgID for every type of file they open are shown once
	shown_programs *utils.Set[string]
}

// load_registered_applications reads the capabilities of the applications in
// the Default apps settings: their names and the ProgIDs they use for
// extensions and URL schemes
func (w *windows_apps) load_registered_applications() {
	for _, root := range []registry.Key{registry.LOCAL_MACHINE, registry.CURRENT_USER} {
		for _, name := range reg_value_names(root, `SOFTWARE\RegisteredApplications`) {
			caps, err := reg_string(root, `SOFTWARE\RegisteredApplications`, name)
			if err != nil || caps == "" {
				continue
			}
			app_name, _ := reg_string(root, caps, "ApplicationName")
			app_name = load_indirect_string(app_name)
			if app_name == "" {
				app_name = name
			}
			for _, sub := range []string{"FileAssociations", "URLAssociations"} {
				for _, ext := range reg_value_names(root, caps+`\`+sub) {
					progid, err := reg_string(root, caps+`\`+sub, ext)
					if err != nil || progid == "" {
						continue
					}
					lext := strings.ToLower(ext)
					w.registered_progids[lext] = append(w.registered_progids[lext], progid)
					if sub == "FileAssociations" {
						w.registered_file_progids = append(w.registered_file_progids, progid)
					}
					if _, found := w.registered_names[strings.ToLower(progid)]; !found {
						w.registered_names[strings.ToLower(progid)] = app_name
					}
				}
			}
		}
	}
}

// find_executable finds the program of Applications\name, which is in the
// App Paths of the registry or in PATH
func find_executable(name string) string {
	for _, root := range []registry.Key{registry.CURRENT_USER, registry.LOCAL_MACHINE} {
		if p, err := reg_string(root, `SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\`+name, ""); err == nil && p != "" {
			return strings.Trim(p, `"`)
		}
	}
	return utils.Which(name)
}

// open_command returns the command line of the default verb of the ProgID,
// and whether it is run with DelegateExecute, a COM object, instead
func open_command(progid string) (cmdline string, delegate bool) {
	verb, _ := reg_string(registry.CLASSES_ROOT, progid+`\shell`, "")
	verbs := []string{"open"}
	if verb != "" {
		// the default verb can be a list
		verb, _, _ = strings.Cut(verb, ",")
		verbs = []string{strings.TrimSpace(verb), "open"}
	}
	for _, v := range verbs {
		key := progid + `\shell\` + v + `\command`
		if reg_has_value(registry.CLASSES_ROOT, key, "DelegateExecute") {
			return "", true
		}
		if cmdline, err := reg_string(registry.CLASSES_ROOT, key, ""); err == nil && cmdline != "" {
			return cmdline, false
		}
	}
	return "", false
}

// entry_for returns the application of the ProgID, or nil if it is not one
func (w *windows_apps) entry_for(progid string) *DesktopEntry {
	key := strings.ToLower(progid)
	if e, found := w.by_progid[key]; found {
		return e
	}
	w.by_progid[key] = nil
	exe_name, is_application := strings.CutPrefix(key, `applications\`)
	// the actions of Explorer, such as burning or zipping, are not applications
	if reg_has_value(registry.CLASSES_ROOT, progid, "NoOpenWith") || strings.HasPrefix(key, "explorer.assocactionid.") {
		return nil
	}
	cmdline, delegate := open_command(progid)
	var args []string
	if cmdline != "" {
		args = split_command(cmdline)
	} else if is_application && !delegate {
		// Windows runs the program itself for applications without a command
		if exe := find_executable(filepath.Base(progid)); exe != "" {
			args = []string{exe, "%1"}
			cmdline = `"` + exe + `" "%1"`
		}
	}
	if len(args) == 0 && !delegate {
		return nil
	}
	e := &DesktopEntry{ID: progid, Path: progid, entry_type: true}
	if len(args) > 0 {
		e.Exec, e.exec_tokens = cmdline, exec_tokens_for_command(args)
	} else {
		e.shell_class = progid
	}
	// the name: of the application in the Default apps settings, of the
	// packaged application, from the registration of the program, from its
	// version resource, its file name
	names := []string{w.registered_names[key]}
	if key == "folder" || key == "directory" {
		names = append(names, "File Explorer")
	}
	if n, err := reg_string(registry.CLASSES_ROOT, progid+`\Application`, "ApplicationName"); err == nil {
		names = append(names, load_indirect_string(n))
	}
	if n, err := reg_string(registry.CLASSES_ROOT, progid, "FriendlyAppName"); err == nil {
		names = append(names, load_indirect_string(n))
	}
	if n, err := reg_string(registry.CLASSES_ROOT, progid+`\shell\open`, "FriendlyAppName"); err == nil {
		names = append(names, load_indirect_string(n))
	}
	if len(args) > 0 {
		names = append(names, file_description(args[0]), strings.TrimSuffix(filepath.Base(args[0]), filepath.Ext(args[0])))
	}
	if is_application {
		names = append(names, strings.TrimSuffix(exe_name, filepath.Ext(exe_name)))
	}
	names = append(names, progid)
	for _, n := range names {
		if n = strings.TrimSpace(n); n != "" {
			if e.Name == "" {
				e.Name = n
			} else if n != e.Name && !slices.Contains(e.Keywords, n) {
				// allow matching on the other names of the application
				e.Keywords = append(e.Keywords, n)
			}
		}
	}
	e.Icon = icon_for(progid, key, is_application, args)
	// the description of the type of file, such as Text Document
	if desc, err := reg_string(registry.CLASSES_ROOT, progid, ""); err == nil {
		e.Comment = load_indirect_string(desc)
	}
	// applications are shown once, by program and by name, as the
	// applications of ProgIDs without commands are known only by name
	name, program := "name:"+strings.ToLower(e.Name), ""
	if len(args) > 0 {
		program = strings.ToLower(args[0])
	}
	if w.shown_programs.Has(name) || (program != "" && w.shown_programs.Has(program)) {
		e.no_display = true
	} else {
		w.shown_programs.Add(name)
		if program != "" {
			w.shown_programs.Add(program)
		}
	}
	w.by_progid[key] = e
	w.db.by_id[e.ID] = e
	w.db.apps = append(w.db.apps, e)
	return e
}

// icon_for returns the icon of the application of the ProgID: the logo of
// packaged applications, which is a file, or an icon resource, path,index
func icon_for(progid, key string, is_application bool, args []string) string {
	if key == "folder" || key == "directory" {
		return filepath.Join(os.Getenv("SystemRoot"), "explorer.exe") + ",0"
	}
	if logo, err := reg_string(registry.CLASSES_ROOT, progid+`\Application`, "ApplicationIcon"); err == nil && logo != "" {
		if p := load_indirect_string(logo); p != "" && filepath.IsAbs(p) {
			return p
		}
	}
	default_icon, _ := reg_string(registry.CLASSES_ROOT, progid+`\DefaultIcon`, "")
	if strings.Contains(default_icon, "%") {
		// often a REG_SZ with variables, rather than a REG_EXPAND_SZ
		if x, err := registry.ExpandString(default_icon); err == nil {
			default_icon = x
		}
	}
	if strings.HasPrefix(default_icon, "@") {
		default_icon = load_indirect_string(default_icon)
	}
	if _, _, ok := parse_icon_resource(default_icon); !ok && !(filepath.IsAbs(default_icon) && strings.EqualFold(filepath.Ext(default_icon), ".png")) {
		default_icon = ""
	}
	// the DefaultIcon of ProgIDs other than those of programs is the icon of
	// the type of file, that of their program is used, if it is not a host
	// for other programs, such as rundll32
	if is_application && default_icon != "" {
		return default_icon
	}
	if len(args) > 0 {
		if base := strings.ToLower(filepath.Base(args[0])); base != "rundll32.exe" && base != "cmd.exe" && strings.HasSuffix(base, ".exe") && filepath.IsAbs(args[0]) {
			return args[0] + ",0"
		}
	}
	return default_icon
}

// scan finds the applications registered for Open with: the programs that
// say how they open files, and the applications of the Default apps settings
// that open files, rather than only URLs
func (w *windows_apps) scan() {
	for _, name := range reg_subkey_names(registry.CLASSES_ROOT, "Applications") {
		subkeys := reg_subkey_names(registry.CLASSES_ROOT, `Applications\`+name)
		if slices.ContainsFunc(subkeys, func(x string) bool {
			return strings.EqualFold(x, "shell") || strings.EqualFold(x, "SupportedTypes")
		}) {
			w.entry_for(`Applications\` + name)
		}
	}
	for _, p := range w.registered_file_progids {
		w.entry_for(p)
	}
}

func (w *windows_apps) sort() {
	slices.SortStableFunc(w.db.apps, func(a, b *DesktopEntry) int {
		if c := strings.Compare(strings.ToLower(a.Name), strings.ToLower(b.Name)); c != 0 {
			return c
		}
		return strings.Compare(a.ID, b.ID)
	})
}

// progids_for returns the default ProgID and the other ProgIDs that can open
// files with the extension, or URLs with the scheme, from the user's
// choices, the registrations of the extension and its perceived type, and
// the Default apps settings
func (w *windows_apps) progids_for(ext_or_scheme string, is_scheme bool) (default_progid string, progids []string) {
	add := func(p string) {
		if p != "" && !slices.ContainsFunc(progids, func(x string) bool { return strings.EqualFold(x, p) }) {
			progids = append(progids, p)
		}
	}
	add_applications := func(names ...string) {
		for _, n := range names {
			if strings.Contains(n, ".") {
				add(`Applications\` + n)
			}
		}
	}
	if is_scheme {
		default_progid, _ = reg_string(registry.CURRENT_USER, `SOFTWARE\Microsoft\Windows\Shell\Associations\UrlAssociations\`+ext_or_scheme+`\UserChoice`, "ProgId")
		if reg_has_value(registry.CLASSES_ROOT, ext_or_scheme, "URL Protocol") {
			if _, delegate := open_command(ext_or_scheme); delegate || default_progid == "" {
				add(ext_or_scheme)
			}
		}
	} else {
		exts := `SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\FileExts\` + ext_or_scheme
		default_progid, _ = reg_string(registry.CURRENT_USER, exts+`\UserChoice`, "ProgId")
		if default_progid == "" {
			default_progid, _ = reg_string(registry.CLASSES_ROOT, ext_or_scheme, "")
		}
		for _, p := range reg_value_names(registry.CLASSES_ROOT, ext_or_scheme+`\OpenWithProgids`) {
			add(p)
		}
		for _, p := range reg_value_names(registry.CURRENT_USER, exts+`\OpenWithProgids`) {
			add(p)
		}
		add_applications(reg_subkey_names(registry.CLASSES_ROOT, ext_or_scheme+`\OpenWithList`)...)
		for _, v := range reg_value_names(registry.CURRENT_USER, exts+`\OpenWithList`) {
			if v != "MRUList" {
				n, _ := reg_string(registry.CURRENT_USER, exts+`\OpenWithList`, v)
				add_applications(n)
			}
		}
		add_applications(reg_subkey_names(registry.CLASSES_ROOT, `SystemFileAssociations\`+ext_or_scheme+`\OpenWithList`)...)
		if perceived, err := reg_string(registry.CLASSES_ROOT, ext_or_scheme, "PerceivedType"); err == nil && perceived != "" {
			add_applications(reg_subkey_names(registry.CLASSES_ROOT, `SystemFileAssociations\`+perceived+`\OpenWithList`)...)
		}
	}
	for _, p := range w.registered_progids[strings.ToLower(ext_or_scheme)] {
		add(p)
	}
	return
}

// lookup fills in the default and associated applications for the MIME type
func (w *windows_apps) lookup(db *AppDatabase, mime string) {
	num_apps := len(db.apps)
	var default_progid string
	var progids []string
	switch {
	case mime == "inode/directory":
		default_progid, progids = "Folder", []string{"Folder", "Directory"}
	case strings.HasPrefix(mime, "x-scheme-handler/"):
		default_progid, progids = w.progids_for(strings.TrimPrefix(mime, "x-scheme-handler/"), true)
	default:
		ext := extension_of(mime)
		if ext == "" {
			return
		}
		default_progid, progids = w.progids_for(ext, false)
	}
	if default_progid != "" {
		if e := w.entry_for(default_progid); e != nil {
			db.defaults[mime] = []string{e.ID}
		}
	}
	for _, p := range progids {
		if e := w.entry_for(p); e != nil && !slices.Contains(db.associations[mime], e.ID) {
			db.associations[mime] = append(db.associations[mime], e.ID)
		}
	}
	if len(db.apps) > num_apps {
		w.sort()
	}
}

// LoadAppDatabase finds the applications registered for Open with. The
// applications for types of files are looked up from the registry when needed.
func LoadAppDatabase() *AppDatabase {
	db := &AppDatabase{
		dirs: XDGDirsFromEnvironment(), by_id: map[string]*DesktopEntry{}, defaults: map[string][]string{},
		associations: map[string][]string{}, mime_ancestors: utils.MimeTypeAncestors,
	}
	w := &windows_apps{db: db, by_progid: map[string]*DesktopEntry{}, registered_names: map[string]string{}, registered_progids: map[string][]string{}, shown_programs: utils.NewSet[string]()}
	w.load_registered_applications()
	w.scan()
	w.sort()
	db.lookup_associations = w.lookup
	return db
}

// The icons of applications are resources of their programs, see
// icon_windows.go, icons that are files and icon themes in the XDG
// directories are also used, as on Linux
func icon_theme_name(dirs *XDGDirs) string { return dirs.IconThemeName() }
