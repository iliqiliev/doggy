/*
 * wgl.c
 * Based on wgl_context.c from GLFW, Copyright (c) 2002-2006 Marcus Geelnard
 * and Copyright (c) 2006-2019 Camilla Löwy
 *
 * Distributed under terms of the GPL3 license.
 */

// OpenGL contexts for Windows

#include "platform.h"
#include "version.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WGL_DRAW_TO_WINDOW_ARB 0x2001
#define WGL_ACCELERATION_ARB 0x2003
#define WGL_SUPPORT_OPENGL_ARB 0x2010
#define WGL_DOUBLE_BUFFER_ARB 0x2011
#define WGL_PIXEL_TYPE_ARB 0x2013
#define WGL_COLOR_BITS_ARB 0x2014
#define WGL_ALPHA_BITS_ARB 0x201b
#define WGL_DEPTH_BITS_ARB 0x2022
#define WGL_STENCIL_BITS_ARB 0x2023
#define WGL_FULL_ACCELERATION_ARB 0x2027
#define WGL_TYPE_RGBA_ARB 0x202b
#define WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB 0x20a9
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001

struct GLSurface {
    HWND window;
    HDC dc;
    HGLRC context;
};

static const GLPlatformHost *host = NULL;
static struct {
    HMODULE opengl32;
    HWND helper_window;
    HDC helper_dc;
    // All contexts share objects with this one, so that they survive all windows being closed
    HGLRC shared_context;
    int pixel_format;

    HGLRC(WINAPI *CreateContext)(HDC);
    BOOL(WINAPI *DeleteContext)(HGLRC);
    PROC(WINAPI *GetProcAddress)(LPCSTR);
    BOOL(WINAPI *MakeCurrent)(HDC, HGLRC);
    HDC(WINAPI *GetCurrentDC)(void);
    HGLRC(WINAPI *GetCurrentContext)(void);
    // From gdi32, which passes them on to the opengl32.dll of the system, or
    // from the opengl32.dll of Mesa when using it, see load_opengl32()
    int(WINAPI *ChoosePixelFormat)(HDC, const PIXELFORMATDESCRIPTOR *);
    int(WINAPI *DescribePixelFormat)(HDC, int, UINT, PIXELFORMATDESCRIPTOR *);
    BOOL(WINAPI *SetPixelFormat)(HDC, int, const PIXELFORMATDESCRIPTOR *);
    BOOL(WINAPI *SwapBuffers)(HDC);

    const char *(WINAPI *GetExtensionsStringARB)(HDC);
    BOOL(WINAPI *ChoosePixelFormatARB)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
    HGLRC(WINAPI *CreateContextAttribsARB)(HDC, HGLRC, const int *);
    BOOL(WINAPI *SwapIntervalEXT)(int);
    bool srgb;
} wgl = {0};

#define win_error(msg) host->set_error("WGL: %s, with Windows error code: %lu", msg, GetLastError())

// The old way of choosing a pixel format, needed to create the context that is
// used to load the functions for the new way
static const PIXELFORMATDESCRIPTOR legacy_format = {
    .nSize = sizeof(PIXELFORMATDESCRIPTOR),
    .nVersion = 1,
    .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
    .iPixelType = PFD_TYPE_RGBA,
    .cColorBits = 24,
    .cAlphaBits = 8};

static HWND
create_helper_window(void) {
    // The pixel format of a window can be set only once, so a new window is needed for every attempt
    return CreateWindowExW(0, L"STATIC", L"kitty OpenGL helper", WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static void
load_extension(const char *name, void *dest) {
    PROC p = wgl.GetProcAddress(name);
    memcpy(dest, &p, sizeof(p));
}

static bool
load_extensions(void) {
    HWND window = create_helper_window();
    if (!window) {
        win_error("Failed to create a helper window");
        return false;
    }
    HDC dc = GetDC(window);
    HGLRC context = NULL;
    bool ok = false;
    const int format = wgl.ChoosePixelFormat(dc, &legacy_format);
    if (!format || !wgl.SetPixelFormat(dc, format, &legacy_format)) win_error("Failed to set the pixel format of the helper window");
    else if (!(context = wgl.CreateContext(dc))) win_error("Failed to create a helper context");
    else {
        HDC old_dc = wgl.GetCurrentDC();
        HGLRC old_context = wgl.GetCurrentContext();
        if (!wgl.MakeCurrent(dc, context)) win_error("Failed to make the helper context current");
        else {
            load_extension("wglGetExtensionsStringARB", &wgl.GetExtensionsStringARB);
            const char *extensions = wgl.GetExtensionsStringARB ? wgl.GetExtensionsStringARB(dc) : NULL;
            if (extensions) {
#define has(x) gl_extension_in_string(x, extensions)
                if (has("WGL_ARB_pixel_format")) load_extension("wglChoosePixelFormatARB", &wgl.ChoosePixelFormatARB);
                if (has("WGL_ARB_create_context") && has("WGL_ARB_create_context_profile"))
                    load_extension("wglCreateContextAttribsARB", &wgl.CreateContextAttribsARB);
                if (has("WGL_EXT_swap_control")) load_extension("wglSwapIntervalEXT", &wgl.SwapIntervalEXT);
                wgl.srgb = has("WGL_ARB_framebuffer_sRGB") || has("WGL_EXT_framebuffer_sRGB");
#undef has
            }
            wgl.MakeCurrent(old_dc, old_context);
            ok = wgl.ChoosePixelFormatARB && wgl.CreateContextAttribsARB;
            if (!ok)
                host->set_error(
                    "WGL: The OpenGL driver is too old or missing. kitty requires working OpenGL %d.%d drivers.",
                    OPENGL_REQUIRED_VERSION_MAJOR,
                    OPENGL_REQUIRED_VERSION_MINOR);
        }
    }
    if (context) wgl.DeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok;
}

static int
choose_pixel_format(HDC dc) {
    // Tried in order, without sRGB and then without requiring a hardware renderer
    for (int attempt = 0; attempt < 3; attempt++) {
        int attribs[32], n = 0;
#define A(name, val)           \
    {                          \
        attribs[n++] = name;   \
        attribs[n++] = val;    \
    }
        A(WGL_DRAW_TO_WINDOW_ARB, TRUE);
        A(WGL_SUPPORT_OPENGL_ARB, TRUE);
        A(WGL_DOUBLE_BUFFER_ARB, TRUE);
        A(WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB);
        A(WGL_COLOR_BITS_ARB, 24);
        A(WGL_ALPHA_BITS_ARB, 8);
        // kitty uses neither depth nor stencil buffers
        A(WGL_DEPTH_BITS_ARB, 0);
        A(WGL_STENCIL_BITS_ARB, 0);
        if (attempt < 2) A(WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB);
        if (attempt < 1 && wgl.srgb) A(WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, TRUE);
        attribs[n] = 0;
#undef A
        int format = 0;
        UINT count = 0;
        if (wgl.ChoosePixelFormatARB(dc, attribs, NULL, 1, &format, &count) && count) return format;
    }
    win_error("Failed to find a suitable pixel format");
    return 0;
}

static bool
set_pixel_format(HDC dc) {
    if (!wgl.pixel_format && !(wgl.pixel_format = choose_pixel_format(dc))) return false;
    PIXELFORMATDESCRIPTOR pfd;
    if (!wgl.DescribePixelFormat(dc, wgl.pixel_format, sizeof(pfd), &pfd) || !wgl.SetPixelFormat(dc, wgl.pixel_format, &pfd)) {
        win_error("Failed to set the pixel format");
        return false;
    }
    return true;
}

static HGLRC
create_context(HDC dc) {
    // Drivers can return a context of just the version asked for, so ask for a
    // newer one than is required first
    static const int versions[][2] = {{3, 3}, {OPENGL_REQUIRED_VERSION_MAJOR, OPENGL_REQUIRED_VERSION_MINOR}};
    for (size_t i = 0; i < sizeof(versions) / sizeof(versions[0]); i++) {
        const int attribs[] = {
            WGL_CONTEXT_MAJOR_VERSION_ARB,
            versions[i][0],
            WGL_CONTEXT_MINOR_VERSION_ARB,
            versions[i][1],
            WGL_CONTEXT_PROFILE_MASK_ARB,
            WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
            0};
        HGLRC ans = wgl.CreateContextAttribsARB(dc, wgl.shared_context, attribs);
        if (ans) return ans;
    }
    host->set_error(
        "WGL: Failed to create an OpenGL context, with Windows error code: 0x%lx. kitty requires working OpenGL %d.%d drivers.",
        GetLastError(),
        OPENGL_REQUIRED_VERSION_MAJOR,
        OPENGL_REQUIRED_VERSION_MINOR);
    return NULL;
}

static void
terminate(void) {
    if (wgl.shared_context) wgl.DeleteContext(wgl.shared_context);
    if (wgl.helper_dc) ReleaseDC(wgl.helper_window, wgl.helper_dc);
    if (wgl.helper_window) DestroyWindow(wgl.helper_window);
    if (wgl.opengl32) FreeLibrary(wgl.opengl32);
    memset(&wgl, 0, sizeof(wgl));
}

static void
utf8_from_wide(const WCHAR *src, char *dest, int dest_sz) {
    if (!WideCharToMultiByte(CP_UTF8, 0, src, -1, dest, dest_sz, NULL, NULL)) snprintf(dest, dest_sz, "(unknown)");
}

// The opengl32.dll of the system, or for software rendering the one of the
// copy of Mesa in the mesa folder next to the module the OpenGL driver is in.
// Both are loaded with their full path, so that a DLL with the same name in
// the current folder or on PATH cannot be loaded instead.
static HMODULE
load_opengl32(bool *is_mesa) {
    *is_mesa = host->renderer() == GPU_RENDERER_SOFTWARE;
    if (!*is_mesa) {
        HMODULE ans = LoadLibraryExW(L"opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!ans) win_error("Failed to load opengl32.dll");
        return ans;
    }
    static WCHAR path[MAX_PATH + 32];
    HMODULE self = NULL;
    DWORD n = 0;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)load_opengl32, &self))
        n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        win_error("Failed to find the location of the OpenGL driver");
        return NULL;
    }
    WCHAR *sep = wcsrchr(path, L'\\');
    wcscpy(sep ? sep + 1 : path, L"mesa\\opengl32.dll");
    // Mesa's own DLLs are in the same folder
    HMODULE ans = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ans) {
        const DWORD err = GetLastError();
        char upath[3 * (MAX_PATH + 32)];
        utf8_from_wide(path, upath, sizeof(upath));
        host->set_error("WGL: Failed to load Mesa for software rendering from %s, with Windows error code: %lu", upath, err);
    }
    return ans;
}

static bool
initialize(void) {
    if (wgl.shared_context) return true;
    bool is_mesa;
    if (!(wgl.opengl32 = load_opengl32(&is_mesa))) return false;
    HMODULE gdi32 = GetModuleHandleW(L"gdi32.dll");
#define L(name, module, prefix)                                                        \
    {                                                                                  \
        FARPROC p = GetProcAddress(module, prefix #name);                              \
        if (!p) {                                                                      \
            win_error("Failed to load the function " prefix #name);                     \
            terminate();                                                               \
            return false;                                                              \
        }                                                                              \
        memcpy(&wgl.name, &p, sizeof(p));                                              \
    }
    L(CreateContext, wgl.opengl32, "wgl");
    L(DeleteContext, wgl.opengl32, "wgl");
    L(GetProcAddress, wgl.opengl32, "wgl");
    L(MakeCurrent, wgl.opengl32, "wgl");
    L(GetCurrentDC, wgl.opengl32, "wgl");
    L(GetCurrentContext, wgl.opengl32, "wgl");
    if (is_mesa) {
        L(ChoosePixelFormat, wgl.opengl32, "wgl");
        L(DescribePixelFormat, wgl.opengl32, "wgl");
        L(SetPixelFormat, wgl.opengl32, "wgl");
        L(SwapBuffers, wgl.opengl32, "wgl");
    } else {
        L(ChoosePixelFormat, gdi32, "");
        L(DescribePixelFormat, gdi32, "");
        L(SetPixelFormat, gdi32, "");
        L(SwapBuffers, gdi32, "");
    }
#undef L
    if (load_extensions()) {
        if (!(wgl.helper_window = create_helper_window())) win_error("Failed to create a helper window");
        else {
            wgl.helper_dc = GetDC(wgl.helper_window);
            if (set_pixel_format(wgl.helper_dc)) wgl.shared_context = create_context(wgl.helper_dc);
        }
    }
    if (wgl.shared_context) return true;
    terminate();
    return false;
}

static bool
choose_native_visual(const GPUNativeWindow *native, const GPUSurfaceConfig *config, uint64_t *visual_id) {
    (void)native;
    (void)config;
    *visual_id = 0;
    return true;
}

static bool
make_current(GLSurface *s) {
    if (!wgl.MakeCurrent) return true;
    if (wgl.MakeCurrent(s ? s->dc : NULL, s ? s->context : NULL)) return true;
    win_error("Failed to make the OpenGL context current");
    return false;
}

static void
surface_destroy(GLSurface *s) {
    if (!s) return;
    if (s->context) {
        if (wgl.GetCurrentContext() == s->context) wgl.MakeCurrent(NULL, NULL);
        wgl.DeleteContext(s->context);
    }
    if (s->dc) ReleaseDC(s->window, s->dc);
    free(s);
}

static GLSurface *
surface_create(const GPUNativeWindow *native, const GPUSurfaceConfig *config, uint32_t width, uint32_t height) {
    (void)config; // all windows can be transparent
    (void)width;
    (void)height;
    if (native->platform != GPU_PLATFORM_WIN32 || !native->handle) {
        host->set_error("WGL: Only Win32 windows are supported");
        return NULL;
    }
    if (!initialize()) return NULL;
    GLSurface *s = calloc(1, sizeof(GLSurface));
    if (!s) {
        host->set_error("WGL: Out of memory");
        return NULL;
    }
    s->window = native->handle;
    s->dc = GetDC(s->window);
    if (!s->dc) win_error("Failed to get the device context of the window");
    else if (set_pixel_format(s->dc)) s->context = create_context(s->dc);
    if (!s->context) {
        surface_destroy(s);
        return NULL;
    }
    return s;
}

static void
surface_resize(GLSurface *s, uint32_t width, uint32_t height) {
    // Done automatically by the system
    (void)s;
    (void)width;
    (void)height;
}

static bool
present(GLSurface *s) {
    if (wgl.SwapBuffers(s->dc)) return true;
    win_error("Failed to swap buffers");
    return false;
}

static void
set_swap_interval(GLSurface *s, int interval) {
    (void)s;
    if (wgl.SwapIntervalEXT) wgl.SwapIntervalEXT(interval);
}

static void
native_changed(GLSurface *s) {
    (void)s;
}

static bool
recreate(GLSurface *s) {
    HGLRC context = create_context(s->dc);
    if (!context) return false;
    wgl.MakeCurrent(NULL, NULL);
    wgl.DeleteContext(s->context);
    s->context = context;
    return make_current(s);
}

static gl_proc
get_proc_address(const char *name) {
    gl_proc ans = NULL;
    PROC p = wgl.GetProcAddress(name);
    // Some drivers return small integers for failure. The functions from
    // OpenGL 1.1 are only available from opengl32.dll.
    const intptr_t val = (intptr_t)p;
    if (val >= -1 && val <= 3) p = (PROC)GetProcAddress(wgl.opengl32, name);
    memcpy(&ans, &p, sizeof(ans));
    return ans;
}

const GLPlatform *
wgl_platform(const GLPlatformHost *h) {
    static const GLPlatform ans = {
        .name = "WGL",
        .choose_native_visual = choose_native_visual,
        .surface_create = surface_create,
        .surface_destroy = surface_destroy,
        .make_current = make_current,
        .surface_resize = surface_resize,
        .present = present,
        .set_swap_interval = set_swap_interval,
        .native_changed = native_changed,
        .recreate = recreate,
        .get_proc_address = get_proc_address,
        .terminate = terminate,
    };
    host = h;
    return &ans;
}
