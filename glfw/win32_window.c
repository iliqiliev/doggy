//========================================================================
// GLFW 3.4 Win32 - www.glfw.org
//------------------------------------------------------------------------
// Copyright (c) 2002-2006 Marcus Geelnard
// Copyright (c) 2006-2019 Camilla Löwy <elmindreda@glfw.org>
//
// This software is provided 'as-is', without any express or implied
// warranty. In no event will the authors be held liable for any damages
// arising from the use of this software.
//
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would
//    be appreciated but is not required.
//
// 2. Altered source versions must be plainly marked as such, and must not
//    be misrepresented as being the original software.
//
// 3. This notice may not be removed or altered from any source
//    distribution.
//
//========================================================================
// Altered from the original for kitty. Needs Windows 11.

// Windows and their input events

#include "internal.h"
#include <imm.h>
#include <limits.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>
#include <windowsx.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

// Utilities {{{
static DWORD
window_style(const _GLFWwindow *window) {
    DWORD style = WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
    if (window->win32.fullscreen.active) return style | WS_POPUP;
    style |= WS_SYSMENU | WS_MINIMIZEBOX;
    if (window->decorated) {
        style |= WS_CAPTION;
        if (window->resizable) style |= WS_MAXIMIZEBOX | WS_THICKFRAME;
    } else style |= WS_POPUP;
    return style;
}

static DWORD
window_ex_style(const _GLFWwindow *window) {
    return WS_EX_APPWINDOW | (window->floating ? WS_EX_TOPMOST : 0);
}

// The size of the borders and title bar, as offsets from the edges of the content area
static RECT
frame_rect(const _GLFWwindow *window, UINT dpi) {
    RECT ans = {0};
    AdjustWindowRectExForDpi(&ans, window_style(window), FALSE, window_ex_style(window), dpi);
    return ans;
}

static UINT
window_dpi(const _GLFWwindow *window) {
    const UINT ans = window->win32.handle ? GetDpiForWindow(window->win32.handle) : 0;
    return ans ? ans : GetDpiForSystem();
}

static void
update_window_styles(const _GLFWwindow *window) {
    HWND hwnd = window->win32.handle;
    const DWORD managed = WS_OVERLAPPEDWINDOW | WS_POPUP;
    RECT r;
    GetClientRect(hwnd, &r);
    MapWindowPoints(hwnd, NULL, (POINT *)&r, 2);
    const RECT f = frame_rect(window, window_dpi(window));
    SetWindowLongW(hwnd, GWL_STYLE, (GetWindowLongW(hwnd, GWL_STYLE) & ~managed) | window_style(window));
    UINT flags = SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER;
    // The size of a maximized window is controlled by the system
    if (IsZoomed(hwnd)) flags |= SWP_NOMOVE | SWP_NOSIZE;
    SetWindowPos(hwnd, NULL, r.left + f.left, r.top + f.top, r.right - r.left + f.right - f.left, r.bottom - r.top + f.bottom - f.top, flags);
}

static void
update_framebuffer_transparency(const _GLFWwindow *window) {
    // Blurring an empty region makes the compositor use the alpha channel of the window
    HRGN region = CreateRectRgn(0, 0, -1, -1);
    const DWM_BLURBEHIND bb = {.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION, .hRgnBlur = region, .fEnable = TRUE};
    DwmEnableBlurBehindWindow(window->win32.handle, &bb);
    DeleteObject(region);
}

void
_glfwUpdateTitlebarThemeWin32(_GLFWwindow *window) {
    const BOOL dark = _glfw.win32.color_scheme == GLFW_COLOR_SCHEME_DARK;
    if (window->win32.handle) DwmSetWindowAttribute(window->win32.handle, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
}

static HICON
create_icon(const GLFWimage *image, int xhot, int yhot, bool is_icon) {
    BITMAPV5HEADER bi = {
        .bV5Size = sizeof(bi),
        .bV5Width = image->width,
        .bV5Height = -(LONG)image->height,
        .bV5Planes = 1,
        .bV5BitCount = 32,
        .bV5Compression = BI_BITFIELDS,
        .bV5RedMask = 0x00ff0000,
        .bV5GreenMask = 0x0000ff00,
        .bV5BlueMask = 0x000000ff,
        .bV5AlphaMask = 0xff000000};
    unsigned char *target = NULL;
    const unsigned char *source = image->pixels;
    HDC dc = GetDC(NULL);
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, (void **)&target, NULL, 0);
    ReleaseDC(NULL, dc);
    HBITMAP mask = CreateBitmap(image->width, image->height, 1, 1, NULL);
    HICON ans = NULL;
    if (color && mask) {
        for (size_t i = 0; i < (size_t)image->width * image->height; i++, target += 4, source += 4) {
            target[0] = source[2];
            target[1] = source[1];
            target[2] = source[0];
            target[3] = source[3];
        }
        ICONINFO ii = {.fIcon = is_icon, .xHotspot = xhot, .yHotspot = yhot, .hbmMask = mask, .hbmColor = color};
        ans = CreateIconIndirect(&ii);
    }
    if (!ans) _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to create an icon or cursor");
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    return ans;
}

static const GLFWimage *
choose_image(int count, const GLFWimage *images, int width, int height) {
    const GLFWimage *ans = NULL;
    int least = INT_MAX;
    for (int i = 0; i < count; i++) {
        const int diff = abs((int)(images[i].width * images[i].height) - width * height);
        if (diff < least) {
            least = diff;
            ans = images + i;
        }
    }
    return ans;
}
// }}}

// The mouse cursor {{{
static void
update_cursor_image(const _GLFWwindow *window) {
    if (window->cursorMode != GLFW_CURSOR_NORMAL) SetCursor(NULL);
    else SetCursor(window->cursor ? window->cursor->win32.handle : LoadCursorW(NULL, IDC_ARROW));
}

static bool
cursor_in_content_area(const _GLFWwindow *window) {
    POINT pos;
    RECT area;
    if (!GetCursorPos(&pos) || WindowFromPoint(pos) != window->win32.handle) return false;
    GetClientRect(window->win32.handle, &area);
    MapWindowPoints(window->win32.handle, NULL, (POINT *)&area, 2);
    return PtInRect(&area, pos);
}

static void
disable_cursor(_GLFWwindow *window) {
    _glfw.win32.disabledCursorWindow = window;
    _glfwPlatformGetCursorPos(window, &_glfw.win32.restoreCursorPosX, &_glfw.win32.restoreCursorPosY);
    update_cursor_image(window);
    _glfwCenterCursorInContentArea(window);
    RECT clip;
    GetClientRect(window->win32.handle, &clip);
    MapWindowPoints(window->win32.handle, NULL, (POINT *)&clip, 2);
    ClipCursor(&clip);
}

static void
enable_cursor(_GLFWwindow *window) {
    _glfw.win32.disabledCursorWindow = NULL;
    ClipCursor(NULL);
    _glfwPlatformSetCursorPos(window, _glfw.win32.restoreCursorPosX, _glfw.win32.restoreCursorPosY);
    update_cursor_image(window);
}
// }}}

// Keyboard {{{
static int
key_mods(void) {
#define down(vk) (GetKeyState(vk) & 0x8000)
#define toggled(vk) (GetKeyState(vk) & 1)
    int mods = 0;
    if (down(VK_SHIFT)) mods |= GLFW_MOD_SHIFT;
    if (down(VK_RCONTROL) || (down(VK_LCONTROL) && !_glfw.win32.altgr_down)) mods |= GLFW_MOD_CONTROL;
    if (down(VK_LMENU) || (down(VK_RMENU) && !_glfw.win32.altgr_down)) mods |= GLFW_MOD_ALT;
    if (down(VK_LWIN) || down(VK_RWIN)) mods |= GLFW_MOD_SUPER;
    if (toggled(VK_CAPITAL)) mods |= GLFW_MOD_CAPS_LOCK;
    if (toggled(VK_NUMLOCK)) mods |= GLFW_MOD_NUM_LOCK;
    return _glfwApplyModifierRemap(mods);
#undef down
#undef toggled
}

static uint32_t
functional_key(UINT vk, UINT scancode, bool extended) {
    if (vk >= VK_F1 && vk <= VK_F24) return GLFW_FKEY_F1 + (vk - VK_F1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return GLFW_FKEY_KP_0 + (vk - VK_NUMPAD0);
    switch (vk) {
        case VK_ESCAPE: return GLFW_FKEY_ESCAPE;
        case VK_TAB: return GLFW_FKEY_TAB;
        case VK_BACK: return GLFW_FKEY_BACKSPACE;
        case VK_RETURN:
            return extended ? GLFW_FKEY_KP_ENTER : GLFW_FKEY_ENTER;
// The keypad keys when num lock is off
#define N(vk, name) \
    case vk: return extended ? GLFW_FKEY_##name : GLFW_FKEY_KP_##name;
            N(VK_INSERT, INSERT)
            N(VK_DELETE, DELETE)
            N(VK_LEFT, LEFT)
            N(VK_RIGHT, RIGHT)
            N(VK_UP, UP)
            N(VK_DOWN, DOWN)
            N(VK_PRIOR, PAGE_UP)
            N(VK_NEXT, PAGE_DOWN)
            N(VK_HOME, HOME)
            N(VK_END, END)
#undef N
        case VK_CLEAR: return GLFW_FKEY_KP_BEGIN;
        case VK_CAPITAL: return GLFW_FKEY_CAPS_LOCK;
        case VK_SCROLL: return GLFW_FKEY_SCROLL_LOCK;
        case VK_NUMLOCK: return GLFW_FKEY_NUM_LOCK;
        case VK_SNAPSHOT: return GLFW_FKEY_PRINT_SCREEN;
        case VK_CANCEL: // Ctrl+Pause
        case VK_PAUSE: return GLFW_FKEY_PAUSE;
        case VK_APPS: return GLFW_FKEY_MENU;
        case VK_DECIMAL: return GLFW_FKEY_KP_DECIMAL;
        case VK_DIVIDE: return GLFW_FKEY_KP_DIVIDE;
        case VK_MULTIPLY: return GLFW_FKEY_KP_MULTIPLY;
        case VK_SUBTRACT: return GLFW_FKEY_KP_SUBTRACT;
        case VK_ADD: return GLFW_FKEY_KP_ADD;
        case VK_SEPARATOR: return GLFW_FKEY_KP_SEPARATOR;
        case VK_MEDIA_PLAY_PAUSE: return GLFW_FKEY_MEDIA_PLAY_PAUSE;
        case VK_MEDIA_STOP: return GLFW_FKEY_MEDIA_STOP;
        case VK_MEDIA_NEXT_TRACK: return GLFW_FKEY_MEDIA_TRACK_NEXT;
        case VK_MEDIA_PREV_TRACK: return GLFW_FKEY_MEDIA_TRACK_PREVIOUS;
        case VK_VOLUME_DOWN: return GLFW_FKEY_LOWER_VOLUME;
        case VK_VOLUME_UP: return GLFW_FKEY_RAISE_VOLUME;
        case VK_VOLUME_MUTE: return GLFW_FKEY_MUTE_VOLUME;
        case VK_SHIFT: return scancode == 0x36 ? GLFW_FKEY_RIGHT_SHIFT : GLFW_FKEY_LEFT_SHIFT;
        case VK_CONTROL: return extended ? GLFW_FKEY_RIGHT_CONTROL : GLFW_FKEY_LEFT_CONTROL;
        case VK_MENU:
            if (!extended) return GLFW_FKEY_LEFT_ALT;
            return _glfw.win32.altgr_down ? GLFW_FKEY_ISO_LEVEL3_SHIFT : GLFW_FKEY_RIGHT_ALT;
        case VK_LWIN: return GLFW_FKEY_LEFT_SUPER;
        case VK_RWIN: return GLFW_FKEY_RIGHT_SUPER;
    }
    return 0;
}

// The character at this position in the US layout, used so that shortcuts work in non-Latin layouts
static uint32_t
us_layout_key(UINT scancode, bool extended) {
    static const char keys[] = "\0\0"
                               "1234567890-=\0\0"
                               "qwertyuiop[]\0\0"
                               "asdfghjkl;'`\0\\"
                               "zxcvbnm,./\0\0\0 ";
    if (extended || scancode >= sizeof(keys)) return 0;
    return (unsigned char)keys[scancode];
}

static uint32_t
first_codepoint(const WCHAR *text, int length) {
    if (length < 1) return 0;
    if (length > 1 && IS_SURROGATE_PAIR(text[0], text[1])) return 0x10000 + ((text[0] - 0xd800u) << 10) + (text[1] - 0xdc00u);
    return text[0];
}

static uint32_t
layout_key(UINT vk, UINT scancode, bool shifted) {
    BYTE state[256] = {0};
    if (shifted) state[VK_SHIFT] = 0x80;
    WCHAR buf[8] = {0};
    // Bit 2 is to not change the state of dead keys. The result is negative for dead keys.
    const int n = ToUnicodeEx(vk, scancode, state, buf, arraysz(buf), 1 << 2, GetKeyboardLayout(0));
    const uint32_t ans = first_codepoint(buf, abs(n));
    return ans < 32 || ans == 127 ? 0 : ans;
}

static bool
is_altgr(void) {
    // Windows sends AltGr as Left Ctrl followed by Right Alt, with the same time
    MSG next;
    const DWORD time = (DWORD)GetMessageTime();
    if (!PeekMessageW(&next, NULL, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE)) return false;
    switch (next.message) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP: return next.wParam == VK_MENU && (HIWORD(next.lParam) & KF_EXTENDED) && next.time == time;
    }
    return false;
}

static void
send_text(_GLFWwindow *window, const char *text) {
    GLFWkeyevent ev = {.action = GLFW_PRESS, .text = text, .ime_state = GLFW_IME_COMMIT_TEXT};
    _glfwInputKeyboard(window, &ev);
}

// Text that does not come from a key press, such as from an IME, the emoji picker or other programs
static void
on_char(_GLFWwindow *window, uint32_t ch) {
    WCHAR buf[2];
    int n = 0;
    if (ch >= 0xd800 && ch < 0xdc00) {
        window->win32.highSurrogate = (WCHAR)ch;
        return;
    }
    if (ch >= 0xdc00 && ch < 0xe000) {
        if (!window->win32.highSurrogate) return;
        buf[n++] = window->win32.highSurrogate;
    }
    window->win32.highSurrogate = 0;
    if (ch < 32 || ch == 127) return;
    buf[n++] = (WCHAR)ch;
    char *text = _glfwUTF8FromWide(buf, n);
    if (text && text[0]) send_text(window, text);
    free(text);
}

// Returns true if the event was handled and should not be processed further by Windows
static bool
on_key(_GLFWwindow *window, UINT msg, UINT vk, LPARAM lparam) {
    const WORD flags = HIWORD(lparam);
    const bool is_press = !(flags & KF_UP), is_sys = msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP;
    UINT scancode = LOBYTE(flags);
    bool extended = flags & KF_EXTENDED;

    // Get the text generated by this key, which TranslateMessage() has already
    // added to the message queue. This also prevents WM_SYSCHAR from beeping.
    WCHAR wide[16];
    int num_chars = 0;
    bool is_dead_key = false;
    if (is_press) {
        MSG ch;
        const UINT first = is_sys ? WM_SYSCHAR : WM_CHAR, last = is_sys ? WM_SYSDEADCHAR : WM_DEADCHAR;
        while (num_chars < (int)arraysz(wide) && PeekMessageW(&ch, window->win32.handle, first, last, PM_REMOVE)) {
            if (ch.message == WM_DEADCHAR || ch.message == WM_SYSDEADCHAR) is_dead_key = true;
            else wide[num_chars++] = (WCHAR)ch.wParam;
        }
    }

    if (vk == VK_PROCESSKEY) return false; // being handled by an IME
    if (vk == VK_PACKET) {                 // text injected by another program with SendInput()
        for (int i = 0; i < num_chars; i++) on_char(window, wide[i]);
        return true;
    }
    if (vk == VK_CONTROL && !extended && is_altgr()) {
        // Only report the Right Alt that follows
        if (is_press) _glfw.win32.altgr_down = true; // reset when Right Alt is released
        return true;
    }
    if (is_dead_key && !num_chars) {
        window->win32.dead_key_pending = true;
        return true;
    }
    if (!scancode) { // some synthetic events do not have one
        scancode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        extended = (scancode & 0xff00) != 0;
        scancode &= 0xff;
    }
    if (vk == VK_SHIFT) extended = false; // set by some CJK IMEs

    GLFWkeyevent ev = {
        .native_key = vk, .native_key_id = (scancode | (extended ? 0x100 : 0)) + 1, .action = is_press ? GLFW_PRESS : GLFW_RELEASE, .mods = key_mods()};
    char text[64] = {0};
    // Windows reports Ctrl+Alt as being the same as AltGr, it is treated as
    // such if it generates text, as otherwise these characters cannot be typed
    if (num_chars && wide[0] >= 32 && wide[0] != 127) {
        const int ctrl_alt = GLFW_MOD_CONTROL | GLFW_MOD_ALT;
        const bool is_level3 = _glfw.win32.altgr_down || (ev.mods & ctrl_alt) == ctrl_alt;
        if (is_level3) ev.mods &= ~ctrl_alt;
        if (!(ev.mods & (ctrl_alt | GLFW_MOD_SUPER))) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, wide, num_chars, text, sizeof(text) - 1, NULL, NULL);
            text[n > 0 ? n : 0] = 0;
            // The key is the resulting character when it depends on more than just shift
            if (is_level3 || window->win32.dead_key_pending) ev.key = first_codepoint(wide, num_chars);
        }
    }
    const bool is_modifier = vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN;
    if (is_press && !is_modifier) window->win32.dead_key_pending = false;
    ev.text = text;

    if (!ev.key) ev.key = functional_key(vk, scancode, extended);
    if (!ev.key) {
        ev.key = layout_key(vk, scancode, false);
        if (!ev.key) ev.key = us_layout_key(scancode, extended);
    }
    if (!ev.key) return false;
    if (ev.key < GLFW_FKEY_FIRST || ev.key > GLFW_FKEY_LAST) {
        if (ev.mods & GLFW_MOD_SHIFT) {
            const uint32_t shifted = layout_key(vk, scancode, true);
            if (shifted != ev.key) ev.shifted_key = shifted;
        }
        const uint32_t alternate = us_layout_key(scancode, extended);
        if (alternate != ev.key) ev.alternate_key = alternate;
    }
    debug_input(
        "%s vk: 0x%x scancode: 0x%x%s mods: 0x%x key: 0x%x shifted: 0x%x alternate: 0x%x text: %s\n",
        is_press ? "Press" : "Release",
        vk,
        scancode,
        extended ? "e" : "",
        ev.mods,
        ev.key,
        ev.shifted_key,
        ev.alternate_key,
        text);

    if (vk == VK_SNAPSHOT && !is_press) {
        // Windows only reports the release
        GLFWkeyevent press = ev;
        press.action = GLFW_PRESS;
        _glfwInputKeyboard(window, &press);
    }
    if (vk == VK_SHIFT && !is_press) {
        // There is no event for the first release when both shift keys are pressed
        GLFWkeyevent other = ev;
        other.native_key_id = (scancode == 0x36 ? 0x2a : 0x36) + 1;
        if (!(GetKeyState(scancode == 0x36 ? VK_LSHIFT : VK_RSHIFT) & 0x8000)) _glfwInputKeyboard(window, &other);
    }
    _glfwInputKeyboard(window, &ev);
    if (vk == VK_MENU && extended && !is_press) _glfw.win32.altgr_down = false;
    // Let Windows handle Alt+F4, but not Alt or F10 by themselves, which open the window menu
    return !(is_sys && vk == VK_F4);
}

void
_glfwPlatformUpdateIMEState(_GLFWwindow *window, const GLFWIMEUpdateEvent *ev) {
    const HWND hwnd = window->win32.handle;
    // NULL when the IME is disabled for the window
    HIMC context = ImmGetContext(hwnd);
    switch (ev->type) {
        case GLFW_IME_UPDATE_FOCUS:
            window->win32.ime_focused = ev->focused;
            if (context && !ev->focused) ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            break;
        case GLFW_IME_UPDATE_CURSOR_POSITION:
            if (context) {
                const POINT pos = {ev->cursor.left, ev->cursor.top};
                const RECT cursor = {ev->cursor.left, ev->cursor.top, ev->cursor.left + ev->cursor.width, ev->cursor.top + ev->cursor.height};
                COMPOSITIONFORM composition = {.dwStyle = CFS_POINT, .ptCurrentPos = pos};
                ImmSetCompositionWindow(context, &composition);
                CANDIDATEFORM candidate = {.dwStyle = CFS_EXCLUDE, .ptCurrentPos = pos, .rcArea = cursor};
                ImmSetCandidateWindow(context, &candidate);
            }
            break;
        case GLFW_IME_UPDATE_ENABLED:
            // Without an input context the IME does nothing for the window,
            // and the keys are received as they are typed
            if (window->imeDisabled && context) ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            if (context) ImmReleaseContext(hwnd, context);
            ImmAssociateContextEx(hwnd, NULL, window->imeDisabled ? 0 : IACE_DEFAULT);
            return;
    }
    if (context) ImmReleaseContext(hwnd, context);
}
// }}}

// Mouse {{{
static void
on_mouse_button(_GLFWwindow *window, UINT msg, WPARAM wparam) {
    int button;
    bool is_press = false;
    switch (msg) {
        case WM_LBUTTONDOWN: is_press = true; /* fallthrough */
        case WM_LBUTTONUP: button = GLFW_MOUSE_BUTTON_LEFT; break;
        case WM_RBUTTONDOWN: is_press = true; /* fallthrough */
        case WM_RBUTTONUP: button = GLFW_MOUSE_BUTTON_RIGHT; break;
        case WM_MBUTTONDOWN: is_press = true; /* fallthrough */
        case WM_MBUTTONUP: button = GLFW_MOUSE_BUTTON_MIDDLE; break;
        default:
            is_press = msg == WM_XBUTTONDOWN;
            // The back and forward buttons, which are numbers 8 and 9 on X11
            button = GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? GLFW_MOUSE_BUTTON_4 : GLFW_MOUSE_BUTTON_5;
            break;
    }
    // Capture the mouse while any button is pressed to get events from outside the window
    bool any_pressed = false;
#define check_pressed \
    for (int i = 0; i <= GLFW_MOUSE_BUTTON_LAST; i++) any_pressed |= window->mouseButtons[i] == GLFW_PRESS
    check_pressed;
    if (!any_pressed) SetCapture(window->win32.handle);
    const GLFWid window_id = window->id;
    _glfwInputMouseClick(window, button, is_press ? GLFW_PRESS : GLFW_RELEASE, key_mods(), _glfwMessageTimeWin32());
    if (!(window = _glfwWindowForId(window_id))) return; // closed by the callback
    any_pressed = false;
    check_pressed;
    if (!any_pressed) ReleaseCapture();
#undef check_pressed
}

static void
on_mouse_move(_GLFWwindow *window, int x, int y) {
    if (!window->win32.cursorTracked) {
        TRACKMOUSEEVENT tme = {.cbSize = sizeof(tme), .dwFlags = TME_LEAVE, .hwndTrack = window->win32.handle};
        TrackMouseEvent(&tme);
        window->win32.cursorTracked = true;
        _glfwInputCursorEnter(window, true);
    }
    double xpos = x, ypos = y;
    if (window->cursorMode == GLFW_CURSOR_DISABLED) {
        if (_glfw.win32.disabledCursorWindow != window) return;
        xpos = window->virtualCursorPosX + x - window->win32.lastCursorPosX;
        ypos = window->virtualCursorPosY + y - window->win32.lastCursorPosY;
    }
    window->win32.lastCursorPosX = x;
    window->win32.lastCursorPosY = y;
    _glfwInputCursorPos(window, xpos, ypos, _glfwMessageTimeWin32());
}

static void
on_wheel(_GLFWwindow *window, int delta, bool horizontal) {
    // WHEEL_DELTA is 120. High resolution wheels and touchpads send smaller
    // amounts. Positive horizontal values are to the left in GLFW.
    const double x = horizontal ? -delta : 0, y = horizontal ? 0 : delta;
    const GLFWScrollEvent ev = {
        .x_offset = x,
        .y_offset = y,
        .unscaled = {.x = x, .y = y},
        .offset_type = GLFW_SCROLL_OFFEST_V120,
        .keyboard_modifiers = key_mods(),
        .source = horizontal ? GLFW_SCROLL_SOURCE_WHEEL_TILT : GLFW_SCROLL_SOURCE_WHEEL,
        .timestamp = _glfwMessageTimeWin32()};
    _glfwInputScroll(window, &ev);
}
// }}}

// Window procedure {{{
static void
on_resize(_GLFWwindow *window, WPARAM type, int width, int height) {
    const bool iconified = type == SIZE_MINIMIZED, maximized = type == SIZE_MAXIMIZED || (window->win32.maximized && type != SIZE_RESTORED);
    const bool iconified_changed = window->win32.iconified != iconified, maximized_changed = window->win32.maximized != maximized;
    window->win32.iconified = iconified;
    window->win32.maximized = maximized;
    if (iconified_changed) _glfwInputWindowIconify(window, iconified);
    if (maximized_changed) _glfwInputWindowMaximize(window, maximized);
    // Minimized windows have no size, keep the old one
    if (!iconified && (width != window->win32.width || height != window->win32.height)) {
        window->win32.width = width;
        window->win32.height = height;
        _glfwInputFramebufferSize(window, width, height);
        _glfwInputWindowSize(window, width, height);
    }
}

static void
on_get_min_max_info(const _GLFWwindow *window, MINMAXINFO *mmi) {
    if (window->win32.fullscreen.active) return;
    const RECT f = frame_rect(window, window_dpi(window));
    const int fw = f.right - f.left, fh = f.bottom - f.top;
    if (window->minwidth != GLFW_DONT_CARE && window->minheight != GLFW_DONT_CARE) mmi->ptMinTrackSize = (POINT){window->minwidth + fw, window->minheight + fh};
    if (window->maxwidth != GLFW_DONT_CARE && window->maxheight != GLFW_DONT_CARE) mmi->ptMaxTrackSize = (POINT){window->maxwidth + fw, window->maxheight + fh};
    if (!window->decorated) {
        // Otherwise maximized windows without decorations cover the taskbar
        MONITORINFO mi = {.cbSize = sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromWindow(window->win32.handle, MONITOR_DEFAULTTONEAREST), &mi)) {
            mmi->ptMaxPosition = (POINT){mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top};
            mmi->ptMaxSize = (POINT){mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top};
        }
    }
}

// Snaps the size being dragged to whole steps of the size increments, from the
// size the window has, as window managers do on X11. Returns whether it applied.
static bool
snap_to_size_increments(const _GLFWwindow *window, WPARAM edge, RECT *r) {
    if (window->widthincr <= 0 || window->heightincr <= 0 || window->win32.maximized || window->win32.fullscreen.active) return false;
    const RECT f = frame_rect(window, window_dpi(window));
    const int fw = f.right - f.left, fh = f.bottom - f.top;
    const int base_w = window->win32.width % window->widthincr, base_h = window->win32.height % window->heightincr;
    const int w = MAX(r->right - r->left - fw - base_w, 0), h = MAX(r->bottom - r->top - fh - base_h, 0);
    int sw = base_w + w - w % window->widthincr + fw, sh = base_h + h - h % window->heightincr + fh;
    // not below the minimum size, which Windows has already applied
    while (window->minwidth != GLFW_DONT_CARE && sw - fw < window->minwidth) sw += window->widthincr;
    while (window->minheight != GLFW_DONT_CARE && sh - fh < window->minheight) sh += window->heightincr;
    if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) r->left = r->right - sw;
    else r->right = r->left + sw;
    if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r->top = r->bottom - sh;
    else r->bottom = r->top + sh;
    return true;
}

static LRESULT CALLBACK
window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    _GLFWwindow *window = (_GLFWwindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!window) return DefWindowProcW(hwnd, msg, wparam, lparam);

    switch (msg) {
        // Focus
        case WM_SETFOCUS:
            _glfwInputWindowFocus(window, true);
            if (window->cursorMode == GLFW_CURSOR_DISABLED) disable_cursor(window);
            return 0;
        case WM_KILLFOCUS:
            if (window->cursorMode == GLFW_CURSOR_DISABLED) enable_cursor(window);
            _glfw.win32.altgr_down = false;
            window->win32.dead_key_pending = false;
            _glfwInputWindowFocus(window, false);
            return 0;

        // Keyboard
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (on_key(window, msg, (UINT)wparam, lparam)) return 0;
            break;
        case WM_CHAR: on_char(window, (uint32_t)wparam); return 0;
        case WM_SYSCHAR:
            if (wparam == VK_SPACE) break; // the window menu, if opened by another program
            return 0;
        case WM_SYSCOMMAND:
            if ((wparam & 0xfff0) == SC_KEYMENU && lparam == 0) return 0; // Alt pressed by itself
            break;

        // Mouse
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: on_mouse_button(window, msg, wparam); return 0;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP: on_mouse_button(window, msg, wparam); return TRUE;
        case WM_MOUSEMOVE: on_mouse_move(window, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)); return 0;
        case WM_MOUSELEAVE:
            window->win32.cursorTracked = false;
            _glfwInputCursorEnter(window, false);
            return 0;
        case WM_MOUSEWHEEL: on_wheel(window, GET_WHEEL_DELTA_WPARAM(wparam), false); return 0;
        case WM_MOUSEHWHEEL: on_wheel(window, GET_WHEEL_DELTA_WPARAM(wparam), true); return 0;
        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                update_cursor_image(window);
                return TRUE;
            }
            break;

        // Size and position
        case WM_ENTERSIZEMOVE:
        case WM_ENTERMENULOOP: _glfwModalLoopWin32(true); break;
        case WM_EXITSIZEMOVE:
        case WM_EXITMENULOOP:
            _glfwModalLoopWin32(false);
            if (window->win32.live_resize_in_progress) {
                window->win32.live_resize_in_progress = false;
                _glfwInputLiveResize(window, false);
            }
            break;
        case WM_SIZING:
            if (!window->win32.live_resize_in_progress) {
                window->win32.live_resize_in_progress = true;
                _glfwInputLiveResize(window, true);
            }
            if (snap_to_size_increments(window, wparam, (RECT *)lparam)) return TRUE;
            break;
        case WM_SIZE: on_resize(window, wparam, LOWORD(lparam), HIWORD(lparam)); return 0;
        case WM_MOVE: _glfwInputWindowPos(window, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)); return 0;
        case WM_GETMINMAXINFO: on_get_min_max_info(window, (MINMAXINFO *)lparam); return 0;
        case WM_DPICHANGED: {
            const RECT *r = (const RECT *)lparam;
            if (window->win32.keep_size_on_dpi_change) {
                // The size was chosen for the monitor it is moved to, such as one
                // remembered there, instead of the scaled one Windows suggests
                const RECT f = frame_rect(window, LOWORD(wparam));
                RECT c;
                GetClientRect(hwnd, &c);
                SetWindowPos(hwnd, NULL, r->left, r->top, c.right + f.right - f.left, c.bottom + f.bottom - f.top, SWP_NOACTIVATE | SWP_NOZORDER);
            } else SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOACTIVATE | SWP_NOZORDER);
            const float scale = LOWORD(wparam) / (float)USER_DEFAULT_SCREEN_DPI;
            _glfwInputWindowContentScale(window, scale, scale);
            return 0;
        }

        // Drawing
        case WM_PAINT: _glfwInputWindowDamage(window); break; // validated by DefWindowProc()
        case WM_ERASEBKGND: return TRUE;
        case WM_NCACTIVATE:
        case WM_NCPAINT:
            // Prevent the title bar from being drawn when restoring minimized windows
            if (!window->decorated || window->win32.fullscreen.active) return TRUE;
            break;
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            if (window->win32.transparent) update_framebuffer_transparency(window);
            return 0;

        case WM_CLOSE: _glfwInputWindowCloseRequest(window); return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool
_glfwRegisterWindowClassWin32(void) {
    WNDCLASSEXW wc = {
        .cbSize = sizeof(wc),
        .style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC, // OpenGL needs CS_OWNDC
        .lpfnWndProc = window_proc,
        .hInstance = _glfw.win32.instance,
        .hCursor = LoadCursorW(NULL, IDC_ARROW),
        .lpszClassName = L"kitty"};
    wc.hIcon = LoadImageW(_glfw.win32.instance, L"KITTY_ICON", IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    _glfw.win32.window_class = RegisterClassExW(&wc);
    if (!_glfw.win32.window_class) _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to register the window class");
    return _glfw.win32.window_class != 0;
}
// }}}

// Creating and destroying windows {{{
int
_glfwPlatformCreateWindow(_GLFWwindow *window, const _GLFWwndconfig *wndconfig, const _GLFWfbconfig *fbconfig, const GLFWLayerShellConfig *lsc) {
    if (lsc) {
        _glfwInputError(GLFW_FEATURE_UNAVAILABLE, "Win32: Panels are not supported");
        return false;
    }
    WCHAR *title = _glfwWideFromUTF8(wndconfig->title);
    if (!title) return false;
    DWORD style = window_style(window);
    if (wndconfig->maximized) style |= WS_MAXIMIZE;
    RECT f = frame_rect(window, GetDpiForSystem());
    HWND hwnd = CreateWindowExW(
        window_ex_style(window),
        MAKEINTATOM(_glfw.win32.window_class),
        title,
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        wndconfig->width + f.right - f.left,
        wndconfig->height + f.bottom - f.top,
        NULL,
        NULL,
        _glfw.win32.instance,
        NULL);
    free(title);
    if (!hwnd) {
        _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to create a window");
        return false;
    }
    window->win32.handle = hwnd;
    if (!wndconfig->maximized && GetDpiForWindow(hwnd) != GetDpiForSystem()) {
        // The monitor the window was placed on has a different DPI, which changes the size of the frame
        f = frame_rect(window, GetDpiForWindow(hwnd));
        SetWindowPos(hwnd, NULL, 0, 0, wndconfig->width + f.right - f.left, wndconfig->height + f.bottom - f.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
    }
    window->win32.maximized = wndconfig->maximized;
    _glfwPlatformGetWindowSize(window, &window->win32.width, &window->win32.height);
    _glfwUpdateTitlebarThemeWin32(window);
    if (fbconfig->transparent) {
        update_framebuffer_transparency(window);
        window->win32.transparent = true;
    }
    // From now on events are delivered to the window
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)window);
    _glfwRegisterDropTargetWin32(window);
    return true;
}

void
_glfwPlatformDestroyWindow(_GLFWwindow *window) {
    if (_glfw.win32.disabledCursorWindow == window) enable_cursor(window);
    if (window->win32.handle) {
        _glfwRevokeDropTargetWin32(window);
        SetWindowLongPtrW(window->win32.handle, GWLP_USERDATA, 0);
        DestroyWindow(window->win32.handle);
        window->win32.handle = NULL;
    }
    if (window->win32.bigIcon) DestroyIcon(window->win32.bigIcon);
    if (window->win32.smallIcon) DestroyIcon(window->win32.smallIcon);
}

GLFWAPI void *
glfwGetWin32Window(GLFWwindow *handle) {
    _GLFW_REQUIRE_INIT_OR_RETURN(NULL);
    return ((_GLFWwindow *)handle)->win32.handle;
}

// Panels, such as the quick access terminal, are not yet supported on Windows
GLFWAPI bool
glfwIsLayerShellSupported(void) {
    return false;
}
// }}}

// Window properties {{{
void
_glfwPlatformSetWindowTitle(_GLFWwindow *window, const char *title) {
    WCHAR *wide = _glfwWideFromUTF8(title);
    if (wide) SetWindowTextW(window->win32.handle, wide);
    free(wide);
}

void
_glfwPlatformSetWindowIcon(_GLFWwindow *window, int count, const GLFWimage *images) {
    HICON big = NULL, small = NULL;
    if (count) {
        const int bw = GetSystemMetrics(SM_CXICON), bh = GetSystemMetrics(SM_CYICON), sw = GetSystemMetrics(SM_CXSMICON), sh = GetSystemMetrics(SM_CYSMICON);
        big = create_icon(choose_image(count, images, bw, bh), 0, 0, true);
        small = create_icon(choose_image(count, images, sw, sh), 0, 0, true);
    }
    // NULL for the icon of the window class
    SendMessageW(window->win32.handle, WM_SETICON, ICON_BIG, (LPARAM)big);
    SendMessageW(window->win32.handle, WM_SETICON, ICON_SMALL, (LPARAM)small);
    if (window->win32.bigIcon) DestroyIcon(window->win32.bigIcon);
    if (window->win32.smallIcon) DestroyIcon(window->win32.smallIcon);
    window->win32.bigIcon = big;
    window->win32.smallIcon = small;
}

void
_glfwPlatformGetWindowPos(_GLFWwindow *window, int *xpos, int *ypos) {
    POINT pos = {0, 0};
    ClientToScreen(window->win32.handle, &pos);
    if (xpos) *xpos = pos.x;
    if (ypos) *ypos = pos.y;
}

void
_glfwPlatformSetWindowPos(_GLFWwindow *window, int xpos, int ypos) {
    const RECT f = frame_rect(window, window_dpi(window));
    window->win32.keep_size_on_dpi_change = true;
    SetWindowPos(window->win32.handle, NULL, xpos + f.left, ypos + f.top, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    window->win32.keep_size_on_dpi_change = false;
}

void
_glfwPlatformGetWindowSize(_GLFWwindow *window, int *width, int *height) {
    RECT r = {0};
    GetClientRect(window->win32.handle, &r);
    if (IsIconic(window->win32.handle)) {
        r.right = window->win32.width;
        r.bottom = window->win32.height;
    }
    if (width) *width = r.right;
    if (height) *height = r.bottom;
}

void
_glfwPlatformSetWindowSize(_GLFWwindow *window, int width, int height) {
    if (window->win32.fullscreen.active) return;
    const RECT f = frame_rect(window, window_dpi(window));
    if (IsZoomed(window->win32.handle)) ShowWindow(window->win32.handle, SW_RESTORE);
    SetWindowPos(
        window->win32.handle, NULL, 0, 0, width + f.right - f.left, height + f.bottom - f.top, SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOMOVE | SWP_NOZORDER);
}

void
_glfwPlatformSetWindowSizeLimits(_GLFWwindow *window, int minwidth UNUSED, int minheight UNUSED, int maxwidth UNUSED, int maxheight UNUSED) {
    // Moving the window to its current position and size applies the limits, see on_get_min_max_info()
    RECT r;
    GetWindowRect(window->win32.handle, &r);
    MoveWindow(window->win32.handle, r.left, r.top, r.right - r.left, r.bottom - r.top, TRUE);
}

void
_glfwPlatformSetWindowAspectRatio(_GLFWwindow *window UNUSED, int numer UNUSED, int denom UNUSED) {}

void
_glfwPlatformSetWindowSizeIncrements(_GLFWwindow *window UNUSED, int widthincr UNUSED, int heightincr UNUSED) {
    // Applied in WM_SIZING, the next time the window is resized
}

void
_glfwPlatformGetFramebufferSize(_GLFWwindow *window, int *width, int *height) {
    _glfwPlatformGetWindowSize(window, width, height);
}

void
_glfwPlatformGetWindowFrameSize(_GLFWwindow *window, int *left, int *top, int *right, int *bottom) {
    const RECT f = frame_rect(window, window_dpi(window));
    if (left) *left = -f.left;
    if (top) *top = -f.top;
    if (right) *right = f.right;
    if (bottom) *bottom = f.bottom;
}

void
_glfwPlatformGetWindowContentScale(_GLFWwindow *window, float *xscale, float *yscale) {
    const float scale = window_dpi(window) / (float)USER_DEFAULT_SCREEN_DPI;
    if (xscale) *xscale = scale;
    if (yscale) *yscale = scale;
}

monotonic_t
_glfwPlatformGetDoubleClickInterval(_GLFWwindow *window UNUSED) {
    return ms_to_monotonic_t(GetDoubleClickTime());
}

void
_glfwPlatformGetKeyboardRepeatDelay(monotonic_t *delay, monotonic_t *interval) {
    int d = 1;
    DWORD speed = 31;
    SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &d, 0);
    SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &speed, 0);
    // 0 to 3 for 250ms to 1s and 0 to 31 for 2.5 to 30 repeats per second
    *delay = ms_to_monotonic_t(250 * (d + 1));
    *interval = ms_double_to_monotonic_t(1000. / (2.5 + speed * 27.5 / 31.));
}

int
_glfwPlatformFramebufferTransparent(_GLFWwindow *window) {
    return window->win32.transparent;
}

void
_glfwPlatformSetWindowResizable(_GLFWwindow *window, bool enabled UNUSED) {
    update_window_styles(window);
}

void
_glfwPlatformSetWindowDecorated(_GLFWwindow *window, bool enabled UNUSED) {
    update_window_styles(window);
}

void
_glfwPlatformSetWindowFloating(_GLFWwindow *window, bool enabled) {
    SetWindowPos(window->win32.handle, enabled ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

static void
set_layered(_GLFWwindow *window, DWORD flag, bool enabled, BYTE alpha) {
    LONG style = GetWindowLongW(window->win32.handle, GWL_EXSTYLE);
    if (enabled) style |= flag | WS_EX_LAYERED;
    else style &= ~(LONG)(flag | (alpha == 255 ? WS_EX_LAYERED : 0));
    SetWindowLongW(window->win32.handle, GWL_EXSTYLE, style);
    if (style & WS_EX_LAYERED) SetLayeredWindowAttributes(window->win32.handle, 0, alpha, LWA_ALPHA);
}

float
_glfwPlatformGetWindowOpacity(_GLFWwindow *window) {
    BYTE alpha = 255;
    DWORD flags = 0;
    if ((GetWindowLongW(window->win32.handle, GWL_EXSTYLE) & WS_EX_LAYERED) && GetLayeredWindowAttributes(window->win32.handle, NULL, &alpha, &flags) &&
        (flags & LWA_ALPHA))
        return alpha / 255.f;
    return 1.f;
}

void
_glfwPlatformSetWindowOpacity(_GLFWwindow *window, float opacity) {
    const bool passthrough = GetWindowLongW(window->win32.handle, GWL_EXSTYLE) & WS_EX_TRANSPARENT;
    set_layered(window, 0, opacity < 1.f || passthrough, (BYTE)(255 * opacity));
}

void
_glfwPlatformSetWindowMousePassthrough(_GLFWwindow *window, bool enabled) {
    set_layered(window, WS_EX_TRANSPARENT, enabled, (BYTE)(255 * _glfwPlatformGetWindowOpacity(window)));
}

int
_glfwPlatformSetWindowBlur(_GLFWwindow *window UNUSED, int blur_radius UNUSED) {
    return 0;
}

void
_glfwPlatformTitlebarSettingsChanged(void) {}

bool
_glfwPlatformSetLayerShellConfig(_GLFWwindow *window UNUSED, const GLFWLayerShellConfig *value UNUSED) {
    return false;
}

const GLFWLayerShellConfig *
_glfwPlatformGetLayerShellConfig(_GLFWwindow *window UNUSED) {
    return NULL;
}
// }}}

// Window state {{{
void
_glfwPlatformIconifyWindow(_GLFWwindow *window) {
    ShowWindow(window->win32.handle, SW_MINIMIZE);
}

void
_glfwPlatformRestoreWindow(_GLFWwindow *window) {
    ShowWindow(window->win32.handle, SW_RESTORE);
}

void
_glfwPlatformMaximizeWindow(_GLFWwindow *window) {
    ShowWindow(window->win32.handle, SW_MAXIMIZE);
}

void
_glfwPlatformShowWindow(_GLFWwindow *window, bool move_to_active_screen UNUSED) {
    ShowWindow(window->win32.handle, SW_SHOWNA);
}

void
_glfwPlatformHideWindow(_GLFWwindow *window) {
    ShowWindow(window->win32.handle, SW_HIDE);
}

void
_glfwPlatformSetWindowAttention(_GLFWwindow *window, bool requested) {
    FLASHWINFO info = {.cbSize = sizeof(info), .hwnd = window->win32.handle, .dwFlags = requested ? FLASHW_TRAY | FLASHW_TIMERNOFG : FLASHW_STOP};
    FlashWindowEx(&info);
}

int
_glfwPlatformWindowBell(_GLFWwindow *window UNUSED) {
    return MessageBeep(MB_OK) ? true : false;
}

void
_glfwPlatformFocusWindow(_GLFWwindow *window) {
    BringWindowToTop(window->win32.handle);
    SetForegroundWindow(window->win32.handle);
    SetFocus(window->win32.handle);
}

static void
set_fullscreen(_GLFWwindow *window, bool enabled, const _GLFWmonitor *monitor) {
    if (window->win32.fullscreen.active == enabled) return;
    HWND hwnd = window->win32.handle;
    if (enabled) {
        window->win32.fullscreen.placement.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(hwnd, &window->win32.fullscreen.placement);
        MONITORINFO mi = {.cbSize = sizeof(mi)};
        if (!GetMonitorInfoW(monitor ? monitor->win32.handle : MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
        window->win32.fullscreen.active = true;
        SetWindowLongW(hwnd, GWL_STYLE, (GetWindowLongW(hwnd, GWL_STYLE) & ~(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE)) | window_style(window));
        const RECT r = mi.rcMonitor;
        SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        window->win32.fullscreen.active = false;
        SetWindowLongW(hwnd, GWL_STYLE, (GetWindowLongW(hwnd, GWL_STYLE) & ~(WS_OVERLAPPEDWINDOW | WS_POPUP)) | window_style(window));
        SetWindowPlacement(hwnd, &window->win32.fullscreen.placement);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

bool
_glfwPlatformToggleFullscreen(_GLFWwindow *window, unsigned int flags UNUSED) {
    set_fullscreen(window, !window->win32.fullscreen.active, NULL);
    return window->win32.fullscreen.active;
}

bool
_glfwPlatformIsFullscreen(_GLFWwindow *window, unsigned int flags UNUSED) {
    return window->win32.fullscreen.active;
}

void
_glfwPlatformSetWindowMonitor(_GLFWwindow *window, _GLFWmonitor *monitor, int xpos, int ypos, int width, int height, int refreshRate UNUSED) {
    // The video mode is never changed
    _glfwInputWindowMonitor(window, monitor);
    set_fullscreen(window, monitor != NULL, monitor);
    if (!monitor) {
        _glfwPlatformSetWindowPos(window, xpos, ypos);
        _glfwPlatformSetWindowSize(window, width, height);
    }
}

int
_glfwPlatformWindowFocused(_GLFWwindow *window) {
    return window->win32.handle == GetActiveWindow();
}

int
_glfwPlatformWindowOccluded(_GLFWwindow *window UNUSED) {
    return false;
}

int
_glfwPlatformWindowIconified(_GLFWwindow *window) {
    return IsIconic(window->win32.handle);
}

int
_glfwPlatformWindowVisible(_GLFWwindow *window) {
    return IsWindowVisible(window->win32.handle);
}

int
_glfwPlatformWindowMaximized(_GLFWwindow *window) {
    return IsZoomed(window->win32.handle);
}

int
_glfwPlatformWindowHovered(_GLFWwindow *window) {
    return cursor_in_content_area(window);
}

void
_glfwPlatformWindowContentsPresented(_GLFWwindow *window UNUSED) {}
// }}}

// Cursor API {{{
void
_glfwPlatformGetCursorPos(_GLFWwindow *window, double *xpos, double *ypos) {
    POINT pos = {0};
    if (GetCursorPos(&pos)) ScreenToClient(window->win32.handle, &pos);
    if (xpos) *xpos = pos.x;
    if (ypos) *ypos = pos.y;
}

void
_glfwPlatformSetCursorPos(_GLFWwindow *window, double xpos, double ypos) {
    POINT pos = {(int)xpos, (int)ypos};
    // So that the resulting WM_MOUSEMOVE is not seen as motion
    window->win32.lastCursorPosX = pos.x;
    window->win32.lastCursorPosY = pos.y;
    ClientToScreen(window->win32.handle, &pos);
    SetCursorPos(pos.x, pos.y);
}

void
_glfwPlatformSetCursorMode(_GLFWwindow *window, int mode) {
    if (_glfwPlatformWindowFocused(window)) {
        if (mode == GLFW_CURSOR_DISABLED) disable_cursor(window);
        else if (_glfw.win32.disabledCursorWindow == window) enable_cursor(window);
    }
    if (cursor_in_content_area(window)) update_cursor_image(window);
}

void
_glfwPlatformSetRawMouseMotion(_GLFWwindow *window UNUSED, bool enabled UNUSED) {}

bool
_glfwPlatformRawMouseMotionSupported(void) {
    return false;
}

int
_glfwPlatformCreateCursor(_GLFWcursor *cursor, const GLFWimage *image, int xhot, int yhot, int count) {
    const GLFWimage *best = choose_image(count, image, GetSystemMetrics(SM_CXCURSOR), GetSystemMetrics(SM_CYCURSOR));
    if (!best) return false;
    // The hotspot is for the first image
    xhot = (int)(xhot * (double)best->width / image->width);
    yhot = (int)(yhot * (double)best->height / image->height);
    cursor->win32.handle = (HCURSOR)create_icon(best, xhot, yhot, false);
    return cursor->win32.handle != NULL;
}

int
_glfwPlatformCreateStandardCursor(_GLFWcursor *cursor, GLFWCursorShape shape) {
    LPCWSTR id = IDC_ARROW;
    switch (shape) {
        case GLFW_DEFAULT_CURSOR:
        case GLFW_INVALID_CURSOR:
        // Windows has no cursors for these
        case GLFW_ZOOM_IN_CURSOR:
        case GLFW_ZOOM_OUT_CURSOR:
        case GLFW_ALIAS_CURSOR:
        case GLFW_COPY_CURSOR: id = IDC_ARROW; break;
        case GLFW_TEXT_CURSOR:
        case GLFW_VERTICAL_TEXT_CURSOR: id = IDC_IBEAM; break;
        case GLFW_POINTER_CURSOR:
        case GLFW_GRAB_CURSOR: id = IDC_HAND; break;
        case GLFW_HELP_CURSOR: id = IDC_HELP; break;
        case GLFW_WAIT_CURSOR: id = IDC_WAIT; break;
        case GLFW_PROGRESS_CURSOR: id = IDC_APPSTARTING; break;
        case GLFW_CROSSHAIR_CURSOR:
        case GLFW_CELL_CURSOR: id = IDC_CROSS; break;
        case GLFW_MOVE_CURSOR:
        case GLFW_GRABBING_CURSOR: id = IDC_SIZEALL; break;
        case GLFW_E_RESIZE_CURSOR:
        case GLFW_W_RESIZE_CURSOR:
        case GLFW_EW_RESIZE_CURSOR: id = IDC_SIZEWE; break;
        case GLFW_N_RESIZE_CURSOR:
        case GLFW_S_RESIZE_CURSOR:
        case GLFW_NS_RESIZE_CURSOR: id = IDC_SIZENS; break;
        case GLFW_NE_RESIZE_CURSOR:
        case GLFW_SW_RESIZE_CURSOR:
        case GLFW_NESW_RESIZE_CURSOR: id = IDC_SIZENESW; break;
        case GLFW_NW_RESIZE_CURSOR:
        case GLFW_SE_RESIZE_CURSOR:
        case GLFW_NWSE_RESIZE_CURSOR: id = IDC_SIZENWSE; break;
        case GLFW_NOT_ALLOWED_CURSOR:
        case GLFW_NO_DROP_CURSOR: id = IDC_NO; break;
    }
    cursor->win32.handle = LoadCursorW(NULL, id);
    cursor->win32.shared = true;
    if (!cursor->win32.handle) _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to create a standard cursor");
    return cursor->win32.handle != NULL;
}

void
_glfwPlatformDestroyCursor(_GLFWcursor *cursor) {
    if (cursor->win32.handle && !cursor->win32.shared) DestroyCursor(cursor->win32.handle);
}

void
_glfwPlatformSetCursor(_GLFWwindow *window, _GLFWcursor *cursor UNUSED) {
    if (cursor_in_content_area(window)) update_cursor_image(window);
}

void
_glfwPlatformChangeCursorTheme(void) {}
// }}}

// Not implemented {{{
const char *
_glfwPlatformGetNativeKeyName(int native_key UNUSED) {
    return NULL;
}

int
_glfwPlatformGetNativeKeyForKey(uint32_t key UNUSED) {
    return 0;
}

bool
_glfwPlatformGrabKeyboard(bool grab UNUSED) {
    return false;
}


void
_glfwPlatformGetRequiredInstanceExtensions(char **extensions UNUSED) {}

int
_glfwPlatformGetPhysicalDevicePresentationSupport(VkInstance instance UNUSED, VkPhysicalDevice device UNUSED, uint32_t queuefamily UNUSED) {
    return false;
}

VkResult
_glfwPlatformCreateWindowSurface(
    VkInstance instance UNUSED, _GLFWwindow *window UNUSED, const VkAllocationCallbacks *allocator UNUSED, VkSurfaceKHR *surface UNUSED) {
    return VK_ERROR_EXTENSION_NOT_PRESENT;
}
// }}}
