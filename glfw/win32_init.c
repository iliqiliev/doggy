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

// Initialization, the event loop and system wide notifications

#include "internal.h"
#include <ole2.h>
#include <stdlib.h>
#include <string.h>

#define WM_KITTY_WAKEUP (WM_APP + 1)
#define MODAL_TIMER_ID 1

// Utilities {{{
WCHAR *
_glfwWideFromUTF8(const char *source) {
    const int count = MultiByteToWideChar(CP_UTF8, 0, source, -1, NULL, 0);
    WCHAR *ans = calloc(count + 1, sizeof(WCHAR));
    if (ans && count) MultiByteToWideChar(CP_UTF8, 0, source, -1, ans, count);
    return ans;
}

char *
_glfwUTF8FromWide(const WCHAR *source, int length) {
    // length is -1 for a null terminated string
    const int size = WideCharToMultiByte(CP_UTF8, 0, source, length, NULL, 0, NULL, NULL);
    char *ans = calloc(size + 1, 1);
    if (ans && size) WideCharToMultiByte(CP_UTF8, 0, source, length, ans, size, NULL, NULL);
    return ans;
}

void
_glfwInputErrorWin32(int error, const char *description) {
    const DWORD code = GetLastError();
    WCHAR buffer[512] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK, NULL, code, 0, buffer, arraysz(buffer), NULL);
    char *message = _glfwUTF8FromWide(buffer, -1);
    _glfwInputError(error, "%s: [%lu] %s", description, code, message ? message : "");
    free(message);
}

// The time of the message being processed, on the clock of monotonic()
monotonic_t
_glfwMessageTimeWin32(void) {
    const monotonic_t now = monotonic();
    const DWORD age = GetTickCount() - (DWORD)GetMessageTime(); // wraps
    return age > MAX_INPUT_EVENT_AGE_SECONDS * 1000u ? now : now - ms_to_monotonic_t(age);
}
// }}}

// Color scheme {{{
static GLFWColorScheme
query_color_scheme(void) {
    DWORD light = 1, sz = sizeof(light);
    const LSTATUS ret = RegGetValueW(
        HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &sz);
    if (ret != ERROR_SUCCESS) return GLFW_COLOR_SCHEME_NO_PREFERENCE;
    return light ? GLFW_COLOR_SCHEME_LIGHT : GLFW_COLOR_SCHEME_DARK;
}

GLFWAPI GLFWColorScheme
glfwGetCurrentSystemColorTheme(bool query_if_unintialized) {
    if (query_if_unintialized) _glfw.win32.color_scheme = query_color_scheme();
    return _glfw.win32.color_scheme;
}

void
_glfwPlatformInputColorScheme(GLFWColorScheme appearance UNUSED) {
    for (_GLFWwindow *w = _glfw.windowListHead; w; w = w->next) _glfwUpdateTitlebarThemeWin32(w);
}
// }}}

// Session state {{{
// Windows asks the top-level windows, including hidden ones such as the
// helper window, whether the session can end when the user logs out, restarts
// or shuts down, and then tells them whether it is ending. The process is
// terminated soon after it is. These are reported with the states of the
// Inhibit desktop portal, as on Linux.
#define SESSION_STATE_RUNNING 1
#define SESSION_STATE_QUERY_END 2
#define SESSION_STATE_ENDING 3
typedef void (*GLFWDBussessionstatefun)(uint32_t);
static GLFWDBussessionstatefun session_state_callback = NULL;

GLFWAPI bool
glfwDBusMonitorSessionState(GLFWDBussessionstatefun callback) {
    session_state_callback = callback;
    return true;
}

static void
report_session_state(uint32_t state) {
    if (session_state_callback) session_state_callback(state);
}
// }}}

// Event loop {{{
static void
tick(void) {
    if (!_glfw.win32.tick_callback || _glfw.win32.in_tick) return;
    _glfw.win32.in_tick = true;
    _glfw.win32.eventLoopData.wakeup_data_read = false;
    _glfw.win32.tick_callback(_glfw.win32.tick_callback_data);
    _glfw.win32.in_tick = false;
}

static LRESULT CALLBACK
helper_window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_KITTY_WAKEUP:
            InterlockedExchange(&_glfw.win32.wakeup_pending, 0);
            _glfw.win32.eventLoopData.wakeup_data_read = true;
            // The main loop is blocked while a modal loop runs, but modal loops do dispatch messages
            if (_glfw.win32.modal_loops) tick();
            return 0;
        case WM_TIMER:
            if (wparam == MODAL_TIMER_ID) {
                dispatchTimers(&_glfw.win32.eventLoopData);
                return 0;
            }
            break;
        case WM_SETTINGCHANGE:
            if (lparam && wcscmp((const WCHAR *)lparam, L"ImmersiveColorSet") == 0) {
                // Sent several times for a single change
                const GLFWColorScheme scheme = query_color_scheme();
                if (scheme != _glfw.win32.color_scheme) {
                    _glfw.win32.color_scheme = scheme;
                    _glfwInputColorScheme(scheme, false);
                }
            }
            break;
        case WM_QUERYENDSESSION:
            // Kitty never blocks the end of the session, it only saves its state
            report_session_state(SESSION_STATE_QUERY_END);
            return TRUE;
        case WM_ENDSESSION: report_session_state(wparam ? SESSION_STATE_ENDING : SESSION_STATE_RUNNING); return 0;
        case WM_DISPLAYCHANGE: _glfwPollMonitorsWin32(); break;
        case WM_KITTY_START_DRAG: _glfwRunDragWin32((GLFWid)lparam); return 0;
        case WM_RENDERFORMAT: _glfwRenderClipboardFormatWin32((UINT)wparam); return 0;
        case WM_RENDERALLFORMATS: _glfwRenderAllClipboardFormatsWin32(); return 0;
        case WM_DESTROYCLIPBOARD:
            if (!_glfw.win32.setting_clipboard) _glfwInputClipboardLost(GLFW_CLIPBOARD);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// Called by windows when Windows starts and stops a modal loop
void
_glfwModalLoopWin32(bool started) {
    if (started) {
        if (_glfw.win32.modal_loops++ == 0) SetTimer(_glfw.win32.helper_window, MODAL_TIMER_ID, USER_TIMER_MINIMUM, NULL);
    } else if (_glfw.win32.modal_loops && --_glfw.win32.modal_loops == 0) KillTimer(_glfw.win32.helper_window, MODAL_TIMER_ID);
}

static void
release_stuck_modifiers(void) {
    // Windows does not always send the release of these, for example, if both
    // shift keys are pressed or a system shortcut using the Windows key is used
    static const struct {
        int vk;
        uint32_t key;
    } keys[] = {{VK_LSHIFT, GLFW_FKEY_LEFT_SHIFT}, {VK_RSHIFT, GLFW_FKEY_RIGHT_SHIFT}, {VK_LWIN, GLFW_FKEY_LEFT_SUPER}, {VK_RWIN, GLFW_FKEY_RIGHT_SUPER}};
    _GLFWwindow *window = _glfwFocusedWindow();
    if (!window) return;
    for (size_t k = 0; k < arraysz(keys); k++) {
        if (GetKeyState(keys[k].vk) & 0x8000) continue;
        for (size_t i = 0; i < arraysz(window->activated_keys); i++) {
            const GLFWkeyevent *pressed = window->activated_keys + i;
            if (pressed->key == keys[k].key && pressed->native_key_id && pressed->action != GLFW_RELEASE) {
                GLFWkeyevent ev = {
                    .key = pressed->key, .native_key = pressed->native_key, .native_key_id = pressed->native_key_id, .action = GLFW_RELEASE, .text = ""};
                _glfwInputKeyboard(window, &ev);
                break;
            }
        }
    }
}

static void
dispatch_messages(void) {
    // Limit the time spent, so that a flood of messages does not delay timers
    const monotonic_t deadline = monotonic() + ms_to_monotonic_t(10);
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            if (_glfw.callbacks.application_close) _glfw.callbacks.application_close(0);
        } else {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (monotonic() >= deadline) break;
    }
    release_stuck_modifiers();
}

static void
wait_for_events(monotonic_t timeout) {
    // A negative timeout means wait forever
    EventLoopData *eld = &_glfw.win32.eventLoopData;
    timeout = prepareForPoll(eld, timeout);
    if (timeout < 0) MsgWaitForMultipleObjectsEx(0, NULL, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    else if (timeout > 0) {
        // Timeouts for wait functions have a resolution of up to 16ms, which is too coarse
        LARGE_INTEGER due = {.QuadPart = -MAX(1, timeout / 100)};
        if (SetWaitableTimer(_glfw.win32.poll_timer, &due, 0, NULL, NULL, FALSE))
            MsgWaitForMultipleObjectsEx(1, &_glfw.win32.poll_timer, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        else MsgWaitForMultipleObjectsEx(0, NULL, monotonic_t_to_ms_ceil(timeout), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    dispatch_messages();
    dispatchTimers(eld);
}

void
_glfwPlatformPollEvents(void) {
    wait_for_events(0);
}

void
_glfwPlatformWaitEvents(void) {
    wait_for_events(-1);
}

void
_glfwPlatformWaitEventsTimeout(monotonic_t timeout) {
    wait_for_events(timeout);
}

void
_glfwPlatformPostEmptyEvent(void) {
    // Can be called from any thread
    if (InterlockedExchange(&_glfw.win32.wakeup_pending, 1) == 0) {
        if (!PostMessageW(_glfw.win32.helper_window, WM_KITTY_WAKEUP, 0, 0)) InterlockedExchange(&_glfw.win32.wakeup_pending, 0);
    }
}

void
_glfwPlatformStopMainLoop(void) {
    if (_glfw.win32.keep_going) {
        _glfw.win32.keep_going = false;
        _glfwPlatformPostEmptyEvent();
    }
}

void
_glfwPlatformRunMainLoop(GLFWtickcallback callback, void *data) {
    _glfw.win32.tick_callback = callback;
    _glfw.win32.tick_callback_data = data;
    _glfw.win32.keep_going = true;
    while (_glfw.win32.keep_going) {
        _glfwPlatformWaitEvents();
        if (_glfw.win32.eventLoopData.wakeup_data_read) tick();
    }
    _glfw.win32.tick_callback = NULL;
}

unsigned long long
_glfwPlatformAddTimer(monotonic_t interval, bool repeats, GLFWuserdatafreefun callback, void *callback_data, GLFWuserdatafreefun free_callback) {
    return addTimer(&_glfw.win32.eventLoopData, "user timer", interval, 1, repeats, callback, callback_data, free_callback);
}

void
_glfwPlatformRemoveTimer(unsigned long long timer_id) {
    removeTimer(&_glfw.win32.eventLoopData, timer_id);
}

void
_glfwPlatformUpdateTimer(unsigned long long timer_id, monotonic_t interval, bool enabled) {
    changeTimerInterval(&_glfw.win32.eventLoopData, timer_id, interval);
    toggleTimer(&_glfw.win32.eventLoopData, timer_id, enabled);
}
// }}}

// Platform API {{{
int
_glfwPlatformInit(bool *supports_window_occlusion) {
    *supports_window_occlusion = false;
    // Fails if already set by the manifest of the executable, which is fine
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    _glfw.win32.instance = GetModuleHandleW(NULL);
    // Timeouts of waits, such as those of the I/O thread, are otherwise
    // rounded up to the system timer tick of 15.6 ms, which delays output
    // and input. Windows 11 ignores this while the windows are not visible.
    _glfw.win32.timer_period_raised = timeBeginPeriod(1) == TIMERR_NOERROR;
    _glfw.win32.poll_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!_glfw.win32.poll_timer) _glfw.win32.poll_timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    if (!_glfw.win32.poll_timer) {
        _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to create the event loop timer");
        return false;
    }
    if (!_glfwRegisterWindowClassWin32()) return false;
    const WNDCLASSEXW wc = {
        .cbSize = sizeof(wc), .lpfnWndProc = helper_window_proc, .hInstance = _glfw.win32.instance, .lpszClassName = L"kitty-helper-window"};
    _glfw.win32.helper_window_class = RegisterClassExW(&wc);
    if (!_glfw.win32.helper_window_class) {
        _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to register the helper window class");
        return false;
    }
    // Not a message only window as those do not get broadcasts such as WM_SETTINGCHANGE
    _glfw.win32.helper_window =
        CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"kitty helper", WS_POPUP, 0, 0, 1, 1, NULL, NULL, _glfw.win32.instance, NULL);
    if (!_glfw.win32.helper_window) {
        _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to create the helper window");
        return false;
    }
    // For drops onto windows, see win32_dnd.c
    const HRESULT hr = OleInitialize(NULL);
    if (SUCCEEDED(hr)) _glfw.win32.ole_initialized = true;
    else _glfwInputError(GLFW_PLATFORM_ERROR, "Win32: Failed to initialize OLE, dropping onto windows will not work: 0x%lx", (unsigned long)hr);
    _glfw.win32.color_scheme = query_color_scheme();
    _glfwPollMonitorsWin32();
    return true;
}

void
_glfwPlatformTerminate(void) {
    if (_glfw.win32.ole_initialized) OleUninitialize();
    if (_glfw.win32.helper_window) DestroyWindow(_glfw.win32.helper_window);
    if (_glfw.win32.helper_window_class) UnregisterClassW(MAKEINTATOM(_glfw.win32.helper_window_class), _glfw.win32.instance);
    if (_glfw.win32.window_class) UnregisterClassW(MAKEINTATOM(_glfw.win32.window_class), _glfw.win32.instance);
    if (_glfw.win32.poll_timer) CloseHandle(_glfw.win32.poll_timer);
    if (_glfw.win32.timer_period_raised) timeEndPeriod(1);
    EventLoopData *eld = &_glfw.win32.eventLoopData;
    removeAllTimers(eld);
    free(eld->timers);
    free(eld->pending_timer_frees);
    memset(&_glfw.win32, 0, sizeof(_glfw.win32));
}

const char *
_glfwPlatformGetVersionString(void) {
    return _GLFW_VERSION_NUMBER " Win32";
}
// }}}
