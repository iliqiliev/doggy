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

#include "internal.h"
#include <stdlib.h>
#include <string.h>

static BOOL CALLBACK
find_handle(HMONITOR handle, HDC dc UNUSED, RECT *rect UNUSED, LPARAM data) {
    MONITORINFOEXW mi = {.cbSize = sizeof(mi)};
    if (GetMonitorInfoW(handle, (MONITORINFO *)&mi)) {
        _GLFWmonitor *monitor = (_GLFWmonitor *)data;
        if (wcscmp(mi.szDevice, monitor->win32.adapterName) == 0) monitor->win32.handle = handle;
    }
    return TRUE;
}

void
_glfwPollMonitorsWin32(void) {
    const int disconnected_count = _glfw.monitorCount;
    _GLFWmonitor **disconnected = NULL;
    if (disconnected_count) {
        disconnected = calloc(disconnected_count, sizeof(_GLFWmonitor *));
        if (!disconnected) return;
        memcpy(disconnected, _glfw.monitors, disconnected_count * sizeof(_GLFWmonitor *));
    }
    DISPLAY_DEVICEW adapter = {.cb = sizeof(adapter)};
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &adapter, 0); i++) {
        if (!(adapter.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
        bool known = false;
        for (int m = 0; m < disconnected_count && !known; m++) {
            if (disconnected[m] && wcscmp(disconnected[m]->win32.adapterName, adapter.DeviceName) == 0) {
                // The handle can change when the display configuration does
                EnumDisplayMonitors(NULL, NULL, find_handle, (LPARAM)disconnected[m]);
                disconnected[m] = NULL;
                known = true;
            }
        }
        if (known) continue;
        DISPLAY_DEVICEW display = {.cb = sizeof(display)};
        if (!EnumDisplayDevicesW(adapter.DeviceName, 0, &display, 0)) display = adapter;
        char *name = _glfwUTF8FromWide(display.DeviceString, -1);
        if (!name) continue;
        HDC dc = CreateDCW(L"DISPLAY", adapter.DeviceName, NULL, NULL);
        _GLFWmonitor *monitor = _glfwAllocMonitor(name, dc ? GetDeviceCaps(dc, HORZSIZE) : 0, dc ? GetDeviceCaps(dc, VERTSIZE) : 0);
        if (dc) DeleteDC(dc);
        free(name);
        wcscpy(monitor->win32.adapterName, adapter.DeviceName);
        EnumDisplayMonitors(NULL, NULL, find_handle, (LPARAM)monitor);
        _glfwInputMonitor(monitor, GLFW_CONNECTED, adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ? _GLFW_INSERT_FIRST : _GLFW_INSERT_LAST);
    }
    for (int m = 0; m < disconnected_count; m++) {
        if (disconnected[m]) _glfwInputMonitor(disconnected[m], GLFW_DISCONNECTED, 0);
    }
    free(disconnected);
}

void
_glfwPlatformFreeMonitor(_GLFWmonitor *monitor UNUSED) {}

MonitorGeometry
_glfwPlatformGetMonitorGeometry(_GLFWmonitor *monitor) {
    MonitorGeometry ans = {0};
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    if (!monitor || !GetMonitorInfoW(monitor->win32.handle, &mi)) return ans;
#define rect(r) (GeometryRect){.x = r.left, .y = r.top, .width = r.right - r.left, .height = r.bottom - r.top}
    ans.full = rect(mi.rcMonitor);
    ans.workarea = rect(mi.rcWork);
#undef rect
    return ans;
}

void
_glfwPlatformGetMonitorPos(_GLFWmonitor *monitor, int *xpos, int *ypos) {
    const MonitorGeometry g = _glfwPlatformGetMonitorGeometry(monitor);
    if (xpos) *xpos = g.full.x;
    if (ypos) *ypos = g.full.y;
}

void
_glfwPlatformGetMonitorWorkarea(_GLFWmonitor *monitor, int *xpos, int *ypos, int *width, int *height) {
    const MonitorGeometry g = _glfwPlatformGetMonitorGeometry(monitor);
    if (xpos) *xpos = g.workarea.x;
    if (ypos) *ypos = g.workarea.y;
    if (width) *width = g.workarea.width;
    if (height) *height = g.workarea.height;
}

void
_glfwPlatformGetMonitorContentScale(_GLFWmonitor *monitor, float *xscale, float *yscale) {
    // There is no function to get the DPI of a monitor in user32.dll, so load the one from shcore.dll
    typedef HRESULT(WINAPI * GetDpiForMonitorFunc)(HMONITOR, int, UINT *, UINT *);
    static GetDpiForMonitorFunc get_dpi = NULL;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        HMODULE shcore = LoadLibraryA("shcore.dll");
        if (shcore) *(void **)&get_dpi = (void *)GetProcAddress(shcore, "GetDpiForMonitor");
    }
    UINT x = 0, y = 0;
    if (!get_dpi || FAILED(get_dpi(monitor->win32.handle, 0 /* MDT_EFFECTIVE_DPI */, &x, &y))) x = y = GetDpiForSystem();
    if (xscale) *xscale = x / (float)USER_DEFAULT_SCREEN_DPI;
    if (yscale) *yscale = y / (float)USER_DEFAULT_SCREEN_DPI;
}

static GLFWvidmode
vidmode_from_devmode(const DEVMODEW *dm) {
    GLFWvidmode ans = {.width = dm->dmPelsWidth, .height = dm->dmPelsHeight, .refreshRate = dm->dmDisplayFrequency};
    _glfwSplitBPP(dm->dmBitsPerPel, &ans.redBits, &ans.greenBits, &ans.blueBits);
    return ans;
}

GLFWvidmode *
_glfwPlatformGetVideoModes(_GLFWmonitor *monitor, int *count) {
    GLFWvidmode *ans = NULL;
    int capacity = 0;
    *count = 0;
    DEVMODEW dm = {.dmSize = sizeof(dm)};
    for (DWORD i = 0; EnumDisplaySettingsW(monitor->win32.adapterName, i, &dm); i++) {
        if (dm.dmBitsPerPel < 15) continue;
        const GLFWvidmode mode = vidmode_from_devmode(&dm);
        bool duplicate = false;
        for (int m = 0; m < *count && !duplicate; m++) duplicate = _glfwCompareVideoModes(ans + m, &mode) == 0;
        if (duplicate) continue;
        if (*count == capacity) {
            GLFWvidmode *n = realloc(ans, (capacity + 128) * sizeof(GLFWvidmode));
            if (!n) break;
            ans = n;
            capacity += 128;
        }
        ans[(*count)++] = mode;
    }
    if (!*count) {
        free(ans);
        ans = calloc(1, sizeof(GLFWvidmode));
        if (ans && _glfwPlatformGetVideoMode(monitor, ans)) *count = 1;
    }
    return ans;
}

bool
_glfwPlatformGetVideoMode(_GLFWmonitor *monitor, GLFWvidmode *mode) {
    DEVMODEW dm = {.dmSize = sizeof(dm)};
    if (!EnumDisplaySettingsW(monitor->win32.adapterName, ENUM_CURRENT_SETTINGS, &dm)) return false;
    *mode = vidmode_from_devmode(&dm);
    return true;
}

bool
_glfwPlatformGetGammaRamp(_GLFWmonitor *monitor UNUSED, GLFWgammaramp *ramp UNUSED) {
    _glfwInputError(GLFW_FEATURE_UNAVAILABLE, "Win32: Gamma ramps are not supported");
    return false;
}

void
_glfwPlatformSetGammaRamp(_GLFWmonitor *monitor UNUSED, const GLFWgammaramp *ramp UNUSED) {
    _glfwInputError(GLFW_FEATURE_UNAVAILABLE, "Win32: Gamma ramps are not supported");
}
