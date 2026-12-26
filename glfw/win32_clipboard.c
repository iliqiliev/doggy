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

// The clipboard. Data is only generated when another application asks for it,
// using delayed rendering.

#include "internal.h"
#include <ctype.h>
#include <limits.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

static UINT
format_for_mime(const char *mime) {
    if (strcmp(mime, "text/plain") == 0) return CF_UNICODETEXT;
    // The name used by web browsers, Office and most image editors
    if (strcmp(mime, "image/png") == 0) return RegisterClipboardFormatW(L"PNG");
    WCHAR *name = _glfwWideFromUTF8(mime);
    const UINT ans = name ? RegisterClipboardFormatW(name) : 0;
    free(name);
    return ans;
}

static bool
open_clipboard(void) {
    // Another application may have it open for a short time
    for (int tries = 0; tries < 10; tries++) {
        if (OpenClipboard(_glfw.win32.helper_window)) return true;
        Sleep(5);
    }
    _glfwInputErrorWin32(GLFW_PLATFORM_ERROR, "Win32: Failed to open the clipboard");
    return false;
}

// Data from the application {{{
static char *
get_own_data(const _GLFWClipboardData *cd, const char *mime, size_t *size) {
    char *ans = NULL;
    size_t capacity = 0;
    *size = 0;
    GLFWDataChunk chunk = cd->get_data(mime, NULL, cd->ctype);
    void *iter = chunk.iter;
    if (!iter) return NULL;
    while (true) {
        chunk = cd->get_data(mime, iter, cd->ctype);
        if (!chunk.sz) break;
        if (*size + chunk.sz + 1 > capacity) {
            capacity = 2 * (*size + chunk.sz + 1);
            char *n = realloc(ans, capacity);
            if (!n) {
                if (chunk.free) chunk.free((void *)chunk.free_data);
                break;
            }
            ans = n;
        }
        memcpy(ans + *size, chunk.data, chunk.sz);
        *size += chunk.sz;
        if (chunk.free) chunk.free((void *)chunk.free_data);
    }
    cd->get_data(NULL, iter, cd->ctype);
    return ans;
}

HGLOBAL
_glfwGlobalFromDataWin32(const void *data, size_t size) {
    HGLOBAL ans = GlobalAlloc(GMEM_MOVEABLE, size ? size : 1);
    if (!ans) return NULL;
    void *p = GlobalLock(ans);
    if (p) memcpy(p, data, size);
    GlobalUnlock(ans);
    return ans;
}

HGLOBAL
_glfwGlobalFromTextWin32(const char *text, size_t size) {
    // Windows applications expect CRLF line endings
    char *crlf = malloc(2 * size + 1);
    if (!crlf) return NULL;
    size_t n = 0;
    for (size_t i = 0; i < size; i++) {
        if (text[i] == '\n' && (!i || text[i - 1] != '\r')) crlf[n++] = '\r';
        crlf[n++] = text[i];
    }
    crlf[n] = 0;
    WCHAR *wide = _glfwWideFromUTF8(crlf);
    free(crlf);
    if (!wide) return NULL;
    HGLOBAL ans = _glfwGlobalFromDataWin32(wide, (wcslen(wide) + 1) * sizeof(WCHAR));
    free(wide);
    return ans;
}

// Must be called with the clipboard open
void
_glfwRenderClipboardFormatWin32(UINT format) {
    const _GLFWClipboardData *cd = &_glfw.clipboard;
    if (!cd->get_data) return;
    for (size_t i = 0; i < cd->num_mime_types; i++) {
        if (format_for_mime(cd->mime_types[i]) != format) continue;
        size_t size;
        char *data = get_own_data(cd, cd->mime_types[i], &size);
        if (data) {
            HGLOBAL g = format == CF_UNICODETEXT ? _glfwGlobalFromTextWin32(data, size) : _glfwGlobalFromDataWin32(data, size);
            if (g && !SetClipboardData(format, g)) GlobalFree(g);
            free(data);
        }
        break;
    }
}

// Called when exiting, so that the data remains available
void
_glfwRenderAllClipboardFormatsWin32(void) {
    if (!OpenClipboard(_glfw.win32.helper_window)) return;
    if (GetClipboardOwner() == _glfw.win32.helper_window) {
        for (size_t i = 0; i < _glfw.clipboard.num_mime_types; i++) _glfwRenderClipboardFormatWin32(format_for_mime(_glfw.clipboard.mime_types[i]));
    }
    CloseClipboard();
}

void
_glfwPlatformSetClipboard(GLFWClipboardType t) {
    // There is no primary selection on Windows, it works only within the application
    if (t == GLFW_PRIMARY_SELECTION || !open_clipboard()) return;
    _glfw.win32.setting_clipboard = true;
    EmptyClipboard();
    for (size_t i = 0; i < _glfw.clipboard.num_mime_types; i++) {
        const UINT format = format_for_mime(_glfw.clipboard.mime_types[i]);
        if (format) SetClipboardData(format, NULL);
    }
    CloseClipboard();
    _glfw.win32.setting_clipboard = false;
}
// }}}

// Data from other applications {{{
static void
get_available_mime_types(GLFWclipboardwritedatafun write_data, void *object) {
    bool ok = true;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) ok = write_data(object, "text/plain", strlen("text/plain"));
    if (ok && IsClipboardFormatAvailable(CF_HDROP)) ok = write_data(object, "text/uri-list", strlen("text/uri-list"));
    if (ok && IsClipboardFormatAvailable(format_for_mime("image/png"))) ok = write_data(object, "image/png", strlen("image/png"));
    for (UINT format = EnumClipboardFormats(0); ok && format; format = EnumClipboardFormats(format)) {
        WCHAR name[256];
        // Formats set by applications that use MIME types for names, such as kitty
        if (GetClipboardFormatNameW(format, name, arraysz(name)) > 0 && wcschr(name, L'/')) {
            char *mime = _glfwUTF8FromWide(name, -1);
            if (mime) ok = write_data(object, mime, strlen(mime));
            free(mime);
        }
    }
}

static void
write_text(const WCHAR *text, size_t max_length, GLFWclipboardwritedatafun write_data, void *object) {
    // Up to the end of the memory, as other applications might not end the text with a null
    const size_t length = wcsnlen(text, max_length);
    char *utf8 = _glfwUTF8FromWide(text, (int)(length < INT_MAX ? length : INT_MAX));
    if (!utf8) return;
    size_t n = 0;
    for (const char *p = utf8; *p; p++) {
        if (p[0] == '\r' && p[1] == '\n') continue;
        utf8[n++] = *p;
    }
    write_data(object, utf8, n);
    free(utf8);
}

static void
write_file_list(HDROP drop, GLFWclipboardwritedatafun write_data, void *object) {
    const UINT count = DragQueryFileW(drop, 0xffffffff, NULL, 0);
    bool ok = true;
    for (UINT i = 0; ok && i < count; i++) {
        const UINT length = DragQueryFileW(drop, i, NULL, 0);
        WCHAR *path = calloc((size_t)length + 1, sizeof(WCHAR));
        if (!path) break;
        DragQueryFileW(drop, i, path, length + 1);
        char *utf8 = _glfwUTF8FromWide(path, -1);
        free(path);
        if (!utf8) break;
        // UNC paths have the server as the host in the URL
        const bool is_unc = strncmp(utf8, "\\\\", 2) == 0;
        ok = is_unc ? write_data(object, "file:", 5) : write_data(object, "file:///", 8);
        for (const char *p = utf8; ok && *p; p++) {
            const unsigned char ch = *p;
            char buf[4];
            if (ch == '\\') ok = write_data(object, "/", 1);
            else if (ch < 128 && (isalnum(ch) || strchr("-_.~/:", ch))) ok = write_data(object, p, 1);
            else {
                snprintf(buf, sizeof(buf), "%%%02X", ch);
                ok = write_data(object, buf, 3);
            }
        }
        if (ok) ok = write_data(object, "\r\n", 2);
        free(utf8);
    }
}

void
_glfwPlatformGetClipboard(GLFWClipboardType clipboard_type, const char *mime_type, GLFWclipboardwritedatafun write_data, void *object) {
    if (clipboard_type == GLFW_PRIMARY_SELECTION) {
        const _GLFWClipboardData *cd = &_glfw.primary;
        if (!cd->get_data) return;
        for (size_t i = 0; i < cd->num_mime_types; i++) {
            if (!mime_type) {
                if (!write_data(object, cd->mime_types[i], strlen(cd->mime_types[i]))) return;
            } else if (strcmp(mime_type, cd->mime_types[i]) == 0) {
                size_t size;
                char *data = get_own_data(cd, mime_type, &size);
                if (data) write_data(object, data, size);
                free(data);
                return;
            }
        }
        return;
    }
    if (!open_clipboard()) return;
    if (!mime_type) get_available_mime_types(write_data, object);
    else {
        const bool is_file_list = strcmp(mime_type, "text/uri-list") == 0 && IsClipboardFormatAvailable(CF_HDROP);
        const UINT format = is_file_list ? CF_HDROP : format_for_mime(mime_type);
        HANDLE handle = format ? GetClipboardData(format) : NULL;
        if (handle) {
            if (is_file_list) write_file_list(handle, write_data, object);
            else {
                const void *data = GlobalLock(handle);
                if (data) {
                    if (format == CF_UNICODETEXT) write_text(data, GlobalSize(handle) / sizeof(WCHAR), write_data, object);
                    else write_data(object, data, GlobalSize(handle));
                    GlobalUnlock(handle);
                }
            }
        }
    }
    CloseClipboard();
}
// }}}
