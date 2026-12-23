package choose_app

import (
	"fmt"
	"image"
	"image/png"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"unsafe"

	"golang.org/x/sys/windows"
)

// The icons of applications on Windows are resources in their programs and
// libraries, given as path,index, where a negative index is the id of the
// resource. They are rendered with the functions of Windows.

var icon_resource_extensions = []string{".exe", ".dll", ".ico", ".icl", ".cpl", ".ocx", ".scr", ".mun"}

// parse_icon_resource splits an icon of the form path,index or path
func parse_icon_resource(src string) (path string, index int, ok bool) {
	path = src
	if i := strings.LastIndexByte(src, ','); i > 0 {
		if n, err := strconv.Atoi(strings.TrimSpace(src[i+1:])); err == nil {
			path, index = src[:i], n
		}
	}
	path = strings.Trim(strings.TrimSpace(path), `"`)
	ext := strings.ToLower(filepath.Ext(path))
	for _, x := range icon_resource_extensions {
		if ext == x && filepath.IsAbs(path) {
			return path, index, true
		}
	}
	return "", 0, false
}

func is_app_bundle(src string) bool {
	_, _, ok := parse_icon_resource(src)
	return ok
}

func app_bundle_stat_path(src string) string {
	path, _, _ := parse_icon_resource(src)
	return path
}

var (
	user32                 = windows.NewLazySystemDLL("user32.dll")
	gdi32                  = windows.NewLazySystemDLL("gdi32.dll")
	procPrivateExtractIcon = user32.NewProc("PrivateExtractIconsW")
	procDrawIconEx         = user32.NewProc("DrawIconEx")
	procDestroyIcon        = user32.NewProc("DestroyIcon")
	procCreateCompatibleDC = gdi32.NewProc("CreateCompatibleDC")
	procCreateDIBSection   = gdi32.NewProc("CreateDIBSection")
	procSelectObject       = gdi32.NewProc("SelectObject")
	procDeleteObject       = gdi32.NewProc("DeleteObject")
	procDeleteDC           = gdi32.NewProc("DeleteDC")
)

type bitmap_info_header struct {
	size                          uint32
	width, height                 int32
	planes, bit_count             uint16
	compression, size_image       uint32
	x_pels_per_meter              int32
	y_pels_per_meter              int32
	colors_used, colors_important uint32
	// the color table of BITMAPINFO, unused for 32 bit bitmaps
	colors [1]uint32
}

const (
	di_mask   = 1
	di_normal = 3
)

// draw_icon draws the icon into a top down 32 bit BGRA bitmap of the size,
// returning its pixels, premultiplied by alpha
func draw_icon(icon windows.Handle, px int, flags uintptr) ([]byte, error) {
	dc, _, err := procCreateCompatibleDC.Call(0)
	if dc == 0 {
		return nil, fmt.Errorf("CreateCompatibleDC failed: %w", err)
	}
	defer procDeleteDC.Call(dc)
	bmi := bitmap_info_header{width: int32(px), height: -int32(px), planes: 1, bit_count: 32}
	bmi.size = uint32(unsafe.Offsetof(bmi.colors))
	var bits unsafe.Pointer
	bmp, _, err := procCreateDIBSection.Call(dc, uintptr(unsafe.Pointer(&bmi)), 0, uintptr(unsafe.Pointer(&bits)), 0, 0)
	if bmp == 0 || bits == nil {
		return nil, fmt.Errorf("CreateDIBSection failed: %w", err)
	}
	defer procDeleteObject.Call(bmp)
	old, _, _ := procSelectObject.Call(dc, bmp)
	defer procSelectObject.Call(dc, old)
	if r, _, err := procDrawIconEx.Call(dc, 0, 0, uintptr(icon), uintptr(px), uintptr(px), 0, 0, flags); r == 0 {
		return nil, fmt.Errorf("DrawIconEx failed: %w", err)
	}
	return append([]byte(nil), unsafe.Slice((*byte)(bits), px*px*4)...), nil
}

// render_app_bundle_icon renders the icon resource as a PNG of the size
func render_app_bundle_icon(src, output_path string, px int) error {
	path, index, ok := parse_icon_resource(src)
	if !ok {
		return fmt.Errorf("not an icon resource: %s", src)
	}
	wpath, err := windows.UTF16FromString(path)
	if err != nil {
		return err
	}
	// MAX_PATH buffer, as the function requires
	buf := make([]uint16, max(len(wpath), windows.MAX_PATH))
	copy(buf, wpath)
	var icon windows.Handle
	var id uint32
	n, _, _ := procPrivateExtractIcon.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(index), uintptr(px), uintptr(px), uintptr(unsafe.Pointer(&icon)), uintptr(unsafe.Pointer(&id)), 1, 0)
	if n == 0 || n == 0xffffffff || icon == 0 {
		return fmt.Errorf("%s has no icon %d", path, index)
	}
	defer procDestroyIcon.Call(uintptr(icon))
	pixels, err := draw_icon(icon, px, di_normal)
	if err != nil {
		return err
	}
	has_alpha := false
	for i := 3; i < len(pixels); i += 4 {
		if pixels[i] != 0 {
			has_alpha = true
			break
		}
	}
	if !has_alpha {
		// icons without alpha are opaque where their mask is black
		mask, err := draw_icon(icon, px, di_mask)
		if err != nil {
			return err
		}
		for i := 0; i < len(pixels); i += 4 {
			if mask[i] == 0 {
				pixels[i+3] = 255
			} else {
				pixels[i], pixels[i+1], pixels[i+2], pixels[i+3] = 0, 0, 0, 0
			}
		}
	}
	img := image.NewRGBA(image.Rect(0, 0, px, px))
	for i := 0; i < len(pixels); i += 4 {
		img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = pixels[i+2], pixels[i+1], pixels[i], pixels[i+3]
	}
	f, err := os.Create(output_path)
	if err != nil {
		return err
	}
	if err = png.Encode(f, img); err != nil {
		f.Close()
		return err
	}
	return f.Close()
}

// find_icon_paths returns the paths to the icons, which for icon resources
// are the resources themselves
func find_icon_paths(dirs *XDGDirs, theme string, px int, names []string) map[string]string {
	var others []string
	ans := make(map[string]string, len(names))
	for _, n := range names {
		if is_app_bundle(n) {
			ans[n] = n
		} else {
			others = append(others, n)
		}
	}
	if len(others) > 0 {
		for k, v := range dirs.FindIcons(theme, px, others...) {
			ans[k] = v
		}
	}
	return ans
}
