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

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif

// GLFW defines this for itself if windows.h has not been included
#undef APIENTRY
#include <windows.h>
#include <dwmapi.h>
#include <timeapi.h>
#include "backend_utils.h"
#include "posix_thread.h"
#include "null_joystick.h"

#define _glfw_dlopen(name) LoadLibraryA(name)
#define _glfw_dlclose(handle) FreeLibrary((HMODULE)handle)
#define _glfw_dlsym(handle, name) (void *)GetProcAddress((HMODULE)handle, name)

#define _GLFW_PLATFORM_WINDOW_STATE _GLFWwindowWin32 win32
#define _GLFW_PLATFORM_LIBRARY_WINDOW_STATE _GLFWlibraryWin32 win32
#define _GLFW_PLATFORM_MONITOR_STATE _GLFWmonitorWin32 win32
#define _GLFW_PLATFORM_CURSOR_STATE _GLFWcursorWin32 win32

typedef struct _GLFWwindowWin32 {
    HWND handle;
    HICON bigIcon, smallIcon;
    bool cursorTracked, iconified, maximized, transparent;
    // Whether the user is currently resizing the window, as opposed to moving it
    bool live_resize_in_progress;
    // The window is being moved by the program, which keeps its size on a monitor with a different DPI
    bool keep_size_on_dpi_change;
    int width, height;
    int lastCursorPosX, lastCursorPosY;
    WCHAR highSurrogate;
    // A dead key was pressed and the next key will be combined with it
    bool dead_key_pending;
    bool ime_focused;
    struct {
        bool active;
        WINDOWPLACEMENT placement;
    } fullscreen;
} _GLFWwindowWin32;

typedef struct _GLFWlibraryWin32 {
    HINSTANCE instance;
    ATOM window_class, helper_window_class;
    // A hidden top level window, receives wakeups, system wide notifications and clipboard requests
    HWND helper_window;
    HANDLE poll_timer;
    EventLoopData eventLoopData;
    volatile LONG wakeup_pending;
    // The number of modal loops, run by Windows when a window is being moved
    // or resized or has its menu open, that are active. _glfwPlatformRunMainLoop()
    // is blocked while they run.
    unsigned modal_loops;
    bool in_tick;
    GLFWtickcallback tick_callback;
    void *tick_callback_data;
    bool keep_going;
    // Left Ctrl is only reported as pressed by Windows because AltGr is
    bool altgr_down;
    bool setting_clipboard;
    bool ole_initialized;
    bool timer_period_raised;
    GLFWColorScheme color_scheme;
    _GLFWwindow *disabledCursorWindow;
    double restoreCursorPosX, restoreCursorPosY;
} _GLFWlibraryWin32;

typedef struct _GLFWmonitorWin32 {
    HMONITOR handle;
    WCHAR adapterName[32];
} _GLFWmonitorWin32;

typedef struct _GLFWcursorWin32 {
    HCURSOR handle;
    // Standard cursors are shared and must not be destroyed
    bool shared;
} _GLFWcursorWin32;

WCHAR *_glfwWideFromUTF8(const char *source);
char *_glfwUTF8FromWide(const WCHAR *source, int length);
void _glfwInputErrorWin32(int error, const char *description);
bool _glfwRegisterWindowClassWin32(void);
void _glfwModalLoopWin32(bool started);
void _glfwPollMonitorsWin32(void);
void _glfwUpdateTitlebarThemeWin32(_GLFWwindow *window);
monotonic_t _glfwMessageTimeWin32(void);

// Drops onto windows and drags from them, in win32_dnd.c
void _glfwRegisterDropTargetWin32(_GLFWwindow *window);
void _glfwRevokeDropTargetWin32(_GLFWwindow *window);
void _glfwRunDragWin32(GLFWid instance_id);
#define WM_KITTY_START_DRAG (WM_APP + 2)

// Memory for the clipboard and drags, in win32_clipboard.c, text is converted
// to UTF-16 with CRLF line endings
HGLOBAL _glfwGlobalFromDataWin32(const void *data, size_t size);
HGLOBAL _glfwGlobalFromTextWin32(const char *text, size_t size);

// The clipboard, in win32_clipboard.c, called by the helper window
void _glfwRenderClipboardFormatWin32(UINT format);
void _glfwRenderAllClipboardFormatsWin32(void);
