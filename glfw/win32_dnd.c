//========================================================================
// GLFW 3.4 Win32 - www.glfw.org
//------------------------------------------------------------------------
// Written for kitty, under the license of GLFW:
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

// Dropping files and text onto windows, with OLE drag and drop. Every window
// has an IDropTarget, registered with RegisterDragDrop(). The data object of a
// drag is only valid while the methods of the drop target are called, so the
// data is read when it is dropped and kept until the drop ends, for clients
// that request it later.

#define COBJMACROS
#include "internal.h"
#include <ole2.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *mime, *data;
    size_t size, offset;
} DropItem;

// The drag over one of our windows, there is only one at a time
static struct {
    GLFWid window_id;
    // The MIME types offered and the working copy given to callbacks, see _glfwInputDropEvent()
    const char **mimes, **copy_mimes;
    size_t mimes_count, copy_mimes_count;
    bool has_files, has_text;
    // The data, read when dropped
    DropItem *items;
    size_t items_count;
} drop;

typedef struct {
    IDropTarget iface;
    LONG refcount;
    GLFWid window_id;
} DropTarget;

static void
free_drop_data(void) {
    for (size_t i = 0; i < drop.mimes_count; i++) free((void *)drop.mimes[i]);
    free(drop.mimes);
    free(drop.copy_mimes);
    for (size_t i = 0; i < drop.items_count; i++) {
        free(drop.items[i].mime);
        free(drop.items[i].data);
    }
    free(drop.items);
    memset(&drop, 0, sizeof(drop));
}

static bool
reset_copy_mimes(void) {
    if (!drop.copy_mimes && drop.mimes_count) {
        if (!(drop.copy_mimes = malloc(drop.mimes_count * sizeof(drop.copy_mimes[0])))) return false;
    }
    if (drop.mimes_count) memcpy(drop.copy_mimes, drop.mimes, drop.mimes_count * sizeof(drop.copy_mimes[0]));
    drop.copy_mimes_count = drop.mimes_count;
    return true;
}

static bool
has_format(IDataObject *data, CLIPFORMAT cf) {
    FORMATETC fmt = {.cfFormat = cf, .dwAspect = DVASPECT_CONTENT, .lindex = -1, .tymed = TYMED_HGLOBAL};
    return IDataObject_QueryGetData(data, &fmt) == S_OK;
}

static void
add_mime(const char *mime) {
    const char **m = realloc(drop.mimes, (drop.mimes_count + 1) * sizeof(drop.mimes[0]));
    if (!m) return;
    drop.mimes = m;
    if ((drop.mimes[drop.mimes_count] = _glfw_strdup(mime))) drop.mimes_count++;
}

static void
read_offered_mimes(IDataObject *data) {
    drop.has_files = has_format(data, CF_HDROP);
    drop.has_text = has_format(data, CF_UNICODETEXT);
    if (drop.has_files) add_mime("text/uri-list");
    if (drop.has_text) {
        add_mime("text/plain;charset=utf-8");
        add_mime("text/plain");
    }
}

static int
source_actions(DWORD effects) {
    int ans = GLFW_DRAG_OPERATION_NONE;
    if (effects & DROPEFFECT_COPY) ans |= GLFW_DRAG_OPERATION_COPY;
    if (effects & DROPEFFECT_MOVE) ans |= GLFW_DRAG_OPERATION_MOVE;
    if (effects & DROPEFFECT_LINK) ans |= GLFW_DRAG_OPERATION_GENERIC;
    return ans;
}

// The effect of dropping, from the operation the window prefers and those the source allows
static DWORD
drop_effect(_GLFWwindow *window, size_t num_accepted, DWORD allowed) {
    if (!num_accepted) return DROPEFFECT_NONE;
    DWORD preferred = DROPEFFECT_COPY;
    switch (window->drop_operation.preferred) {
        case GLFW_DRAG_OPERATION_NONE: return DROPEFFECT_NONE;
        case GLFW_DRAG_OPERATION_MOVE: preferred = DROPEFFECT_MOVE; break;
        case GLFW_DRAG_OPERATION_COPY:
        case GLFW_DRAG_OPERATION_GENERIC: preferred = DROPEFFECT_COPY; break;
    }
    if (allowed & preferred) return preferred;
    if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
    if (allowed & DROPEFFECT_MOVE) return DROPEFFECT_MOVE;
    return DROPEFFECT_NONE;
}

static size_t
input_drop_event(_GLFWwindow *window, GLFWDropEventType type, POINTL pt) {
    if (!reset_copy_mimes()) return 0;
    POINT p = {pt.x, pt.y};
    ScreenToClient(window->win32.handle, &p);
    size_t n = _glfwInputDropEvent(window, type, p.x, p.y, drop.copy_mimes, drop.copy_mimes_count, false);
    // The callback can end the drop, freeing the mimes
    drop.copy_mimes_count = drop.copy_mimes ? n : 0;
    return drop.copy_mimes_count;
}

// Reading the dropped data {{{
static void
add_item(const char *mime, char *data, size_t size) {
    DropItem *items = realloc(drop.items, (drop.items_count + 1) * sizeof(drop.items[0]));
    if (!items) {
        free(data);
        return;
    }
    drop.items = items;
    DropItem *it = drop.items + drop.items_count;
    *it = (DropItem){.mime = _glfw_strdup(mime), .data = data, .size = size};
    if (it->mime) drop.items_count++;
    else free(data);
}

typedef struct {
    char *buf;
    size_t len, capacity;
    bool failed;
} Buffer;

static void
append(Buffer *buf, const char *s, size_t n) {
    if (buf->failed) return;
    if (buf->len + n + 1 > buf->capacity) {
        const size_t needed = buf->len + n + 256, doubled = buf->capacity * 2;
        const size_t cap = MAX(doubled, needed);
        char *nb = realloc(buf->buf, cap);
        if (!nb) {
            buf->failed = true;
            return;
        }
        buf->buf = nb;
        buf->capacity = cap;
    }
    memcpy(buf->buf + buf->len, s, n);
    buf->len += n;
    buf->buf[buf->len] = 0;
}

// A file:// URI for a path, file:///C:/x for C:\x and file://server/share/x for \\server\share\x
static void
append_file_uri(Buffer *b, const char *path) {
    append(b, "file://", 7);
    if (path[0] == '\\' && path[1] == '\\') path += 2;
    else append(b, "/", 1);
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        const unsigned char c = *p;
        if (c == '\\') append(b, "/", 1);
        else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~/:!$&'()*+,;=@", c)) {
            append(b, (const char *)p, 1);
        } else {
            char e[3] = {'%', hex[c >> 4], hex[c & 15]};
            append(b, e, 3);
        }
    }
}

static void
read_files(IDataObject *data) {
    FORMATETC fmt = {.cfFormat = CF_HDROP, .dwAspect = DVASPECT_CONTENT, .lindex = -1, .tymed = TYMED_HGLOBAL};
    STGMEDIUM medium = {0};
    if (IDataObject_GetData(data, &fmt, &medium) != S_OK) return;
    HDROP hdrop = GlobalLock(medium.hGlobal);
    if (hdrop) {
        Buffer b = {0};
        const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, NULL, 0);
        for (UINT i = 0; i < count; i++) {
            const UINT len = DragQueryFileW(hdrop, i, NULL, 0);
            WCHAR *wpath = calloc(len + 1, sizeof(WCHAR));
            if (!wpath) continue;
            DragQueryFileW(hdrop, i, wpath, len + 1);
            char *path = _glfwUTF8FromWide(wpath, -1);
            free(wpath);
            if (path) {
                append_file_uri(&b, path);
                append(&b, "\r\n", 2);
                free(path);
            }
        }
        GlobalUnlock(medium.hGlobal);
        if (b.failed || !b.buf) free(b.buf);
        else add_item("text/uri-list", b.buf, b.len);
    }
    ReleaseStgMedium(&medium);
}

static void
read_text(IDataObject *data) {
    FORMATETC fmt = {.cfFormat = CF_UNICODETEXT, .dwAspect = DVASPECT_CONTENT, .lindex = -1, .tymed = TYMED_HGLOBAL};
    STGMEDIUM medium = {0};
    if (IDataObject_GetData(data, &fmt, &medium) != S_OK) return;
    const WCHAR *wtext = GlobalLock(medium.hGlobal);
    if (wtext) {
        // The text may not be terminated within the memory it is in
        const size_t max_chars = GlobalSize(medium.hGlobal) / sizeof(WCHAR);
        WCHAR *t = calloc(max_chars + 1, sizeof(WCHAR));
        if (t) {
            memcpy(t, wtext, max_chars * sizeof(WCHAR));
            char *text = _glfwUTF8FromWide(t, -1);
            free(t);
            if (text) {
                const size_t len = strlen(text);
                char *copy = _glfw_strdup(text);
                if (copy) add_item("text/plain", copy, len);
                add_item("text/plain;charset=utf-8", text, len);
            }
        }
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
}

static DropItem *
item_for_mime(const char *mime) {
    for (size_t i = 0; i < drop.items_count; i++) {
        if (strcmp(drop.items[i].mime, mime) == 0) return drop.items + i;
    }
    return NULL;
}

typedef struct {
    char *mime;
    GLFWid window_id;
} NotifyData;

static void
free_notify_data(unsigned long long timer_id UNUSED, void *x) {
    NotifyData *d = x;
    free(d->mime);
    free(d);
}

static void
notify_data_available(unsigned long long timer_id UNUSED, void *x) {
    NotifyData *d = x;
    const char *mimes[1] = {d->mime};
    _GLFWwindow *window = _glfwWindowForId(d->window_id);
    if (window && item_for_mime(d->mime)) _glfwInputDropEvent(window, GLFW_DROP_DATA_AVAILABLE, 0, 0, mimes, 1, false);
}

// Tell the window that data is available on the next tick of the event loop,
// as the data is read in its callback
static void
send_data_available(_GLFWwindow *window, const char *mime) {
    NotifyData *d = malloc(sizeof(NotifyData));
    if (!d) return;
    d->window_id = window->id;
    if (!(d->mime = _glfw_strdup(mime))) {
        free(d);
        return;
    }
    _glfwPlatformAddTimer(0, false, notify_data_available, d, free_notify_data);
}

int
_glfwPlatformRequestDropData(_GLFWwindow *window, const char *mime) {
    DropItem *it = item_for_mime(mime);
    if (!it) return ENOENT;
    it->offset = 0;
    send_data_available(window, mime);
    return 0;
}

ssize_t
_glfwPlatformReadAvailableDropData(GLFWwindow *w, GLFWDropEvent *ev, char *buffer, size_t sz) {
    DropItem *it = item_for_mime(ev->mimes[0]);
    if (!it) return -ENOENT;
    const size_t n = MIN(sz, it->size - it->offset);
    memcpy(buffer, it->data + it->offset, n);
    it->offset += n;
    // Called again until the end of the data is read
    if (n) send_data_available((_GLFWwindow *)w, ev->mimes[0]);
    return n;
}

void
_glfwPlatformEndDrop(GLFWwindow *w UNUSED, GLFWDragOperationType op UNUSED) {
    free_drop_data();
}

void
_glfwPlatformRequestDropUpdate(_GLFWwindow *window UNUSED) {
    // DragOver() is called periodically while the drag is over the window
}
// }}}

// IDropTarget {{{
static HRESULT STDMETHODCALLTYPE
dt_query_interface(IDropTarget *self, REFIID riid, void **ans) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDropTarget)) {
        *ans = self;
        IDropTarget_AddRef(self);
        return S_OK;
    }
    *ans = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE
dt_add_ref(IDropTarget *self) {
    return InterlockedIncrement(&((DropTarget *)self)->refcount);
}

static ULONG STDMETHODCALLTYPE
dt_release(IDropTarget *self) {
    const LONG ans = InterlockedDecrement(&((DropTarget *)self)->refcount);
    if (!ans) free(self);
    return ans;
}

static HRESULT STDMETHODCALLTYPE
dt_drag_enter(IDropTarget *self, IDataObject *data, DWORD key_state UNUSED, POINTL pt, DWORD *effect) {
    _GLFWwindow *window = _glfwWindowForId(((DropTarget *)self)->window_id);
    free_drop_data();
    if (!window) {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    drop.window_id = window->id;
    read_offered_mimes(data);
    window->drop_operation.source_actions = source_actions(*effect);
    const size_t n = drop.mimes_count ? input_drop_event(window, GLFW_DROP_ENTER, pt) : 0;
    *effect = drop_effect(window, n, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dt_drag_over(IDropTarget *self, DWORD key_state UNUSED, POINTL pt, DWORD *effect) {
    _GLFWwindow *window = _glfwWindowForId(((DropTarget *)self)->window_id);
    if (!window || !drop.mimes_count || drop.window_id != window->id) {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    window->drop_operation.source_actions = source_actions(*effect);
    const size_t n = input_drop_event(window, GLFW_DROP_MOVE, pt);
    *effect = drop_effect(window, n, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dt_drag_leave(IDropTarget *self) {
    _GLFWwindow *window = _glfwWindowForId(((DropTarget *)self)->window_id);
    if (window && drop.mimes_count && drop.window_id == window->id) input_drop_event(window, GLFW_DROP_LEAVE, (POINTL){0});
    free_drop_data();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dt_drop(IDropTarget *self, IDataObject *data, DWORD key_state UNUSED, POINTL pt, DWORD *effect) {
    _GLFWwindow *window = _glfwWindowForId(((DropTarget *)self)->window_id);
    if (!window || !drop.mimes_count || drop.window_id != window->id) {
        free_drop_data();
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    if (drop.has_files) read_files(data);
    if (drop.has_text) read_text(data);
    const DWORD allowed = *effect;
    window->drop_operation.source_actions = source_actions(allowed);
    const size_t n = input_drop_event(window, GLFW_DROP_DROP, pt);
    *effect = drop_effect(window, n, allowed);
    // The callback can end the drop, freeing the mimes, see input_drop_event()
    for (size_t i = 0; i < n && drop.copy_mimes; i++) _glfwPlatformRequestDropData(window, drop.copy_mimes[i]);
    return S_OK;
}

static IDropTargetVtbl drop_target_vtbl = {
    .QueryInterface = dt_query_interface,
    .AddRef = dt_add_ref,
    .Release = dt_release,
    .DragEnter = dt_drag_enter,
    .DragOver = dt_drag_over,
    .DragLeave = dt_drag_leave,
    .Drop = dt_drop,
};
// }}}

// Called when windows are created and destroyed, OLE must have been initialized on the thread
void
_glfwRegisterDropTargetWin32(_GLFWwindow *window) {
    DropTarget *dt = calloc(1, sizeof(DropTarget));
    if (!dt) return;
    dt->iface.lpVtbl = &drop_target_vtbl;
    dt->refcount = 1;
    dt->window_id = window->id;
    HRESULT hr = RegisterDragDrop(window->win32.handle, &dt->iface);
    if (FAILED(hr)) _glfwInputError(GLFW_PLATFORM_ERROR, "Win32: Failed to register the window for drops: 0x%lx", (unsigned long)hr);
    // RegisterDragDrop() holds a reference while the window is registered
    IDropTarget_Release(&dt->iface);
}

void
_glfwRevokeDropTargetWin32(_GLFWwindow *window) {
    if (drop.window_id == window->id) free_drop_data();
    RevokeDragDrop(window->win32.handle);
}
