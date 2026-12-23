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

// Dropping onto windows and dragging from them, with OLE drag and drop. Every
// window has an IDropTarget, registered with RegisterDragDrop(). The data
// object of a drag is only valid while the methods of the drop target are
// called, so the data is read when it is dropped and kept until the drop ends,
// for clients that request it later. Drags from windows are described with
// the drag source below.

#define COBJMACROS
#include "internal.h"
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdlib.h>
#include <string.h>

// Our own drags, dropped onto our windows, are given with their MIME types
static bool is_own_drag(IDataObject *data);
static bool own_drag_data(const char *mime, char **data, size_t *size);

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
    if (is_own_drag(data)) {
        for (size_t i = 0; i < _glfw.drag.item_count; i++) add_mime(_glfw.drag.items[i].mime_type);
        return;
    }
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

// Whether the drop was ended, and how, while Drop() ran the callback
static struct {
    bool in_drop, ended;
    GLFWDragOperationType operation;
} drop_end;

void
_glfwPlatformEndDrop(GLFWwindow *w UNUSED, GLFWDragOperationType op) {
    if (drop_end.in_drop) {
        drop_end.ended = true;
        drop_end.operation = op;
    }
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
    if (is_own_drag(data)) {
        for (size_t i = 0; i < drop.mimes_count; i++) {
            char *d;
            size_t sz;
            if (own_drag_data(drop.mimes[i], &d, &sz)) add_item(drop.mimes[i], d, sz);
        }
    }
    if (drop.has_files) read_files(data);
    if (drop.has_text) read_text(data);
    const DWORD allowed = *effect;
    const bool has_files = drop.has_files;
    window->drop_operation.source_actions = source_actions(allowed);
    memset(&drop_end, 0, sizeof(drop_end));
    drop_end.in_drop = true;
    const size_t n = input_drop_event(window, GLFW_DROP_DROP, pt);
    drop_end.in_drop = false;
    if (drop_end.ended) {
        // Drops of kitty's own tabs and windows, and refused drops, end at once
        switch (drop_end.operation) {
            case GLFW_DRAG_OPERATION_NONE: *effect = DROPEFFECT_NONE; break;
            case GLFW_DRAG_OPERATION_MOVE: *effect = allowed & DROPEFFECT_MOVE ? DROPEFFECT_MOVE : allowed & DROPEFFECT_COPY; break;
            default: *effect = allowed & DROPEFFECT_COPY ? DROPEFFECT_COPY : allowed & DROPEFFECT_MOVE; break;
        }
    } else {
        // kitty reads the data now, or a program in it requests it later. Both
        // were accepted. The data was read above, so a source can delete it
        // after a move, except for files: their contents are read later, and
        // programs move them themselves, so the source is told they were
        // copied.
        *effect = drop_effect(window, n || drop.mimes_count ? 1 : 0, allowed);
        if (has_files && *effect == DROPEFFECT_MOVE) *effect = allowed & DROPEFFECT_COPY ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    }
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

// Dragging from windows {{{
// A drag is run by DoDragDrop(), which returns when it ends. The main loop
// keeps running in the modal loop that DoDragDrop() runs until then, see
// _glfwModalLoopWin32(). It is started from the event loop after
// glfwStartDrag() returns, as the application sets the drag up after that. The
// data of the drag is offered as text, as files for file:// URIs of
// text/uri-list and in formats named for its MIME types, see own_format().

typedef struct {
    FORMATETC fmt;
    STGMEDIUM medium;
} StoredFormat;

typedef struct {
    char *mime, *data;
    size_t size;
} CachedData;

typedef struct {
    IDataObject iface;
    LONG refcount;
    GLFWid instance_id;
    // Formats set by others, such as the drag image of the shell
    StoredFormat *stored;
    size_t stored_count;
    // The data of the application is read once, the data of clients can only be read once
    CachedData *cache;
    size_t cache_count;
} DataObject;

typedef struct {
    IDropSource iface;
    LONG refcount;
} DropSource;

typedef struct {
    unsigned char *pixels;
    int width, height;
} Thumbnail;

static struct {
    bool running;
    // The drag started while one was running, it is run when that ends
    GLFWid queued_instance_id;
    bool escaped; // the drag was canceled with the Escape key
    Thumbnail thumbnail;
    DataObject *data_object;
} source;

static bool
is_current_drag(GLFWid instance_id) {
    return _glfw.drag.items && instance_id == _glfw.drag.instance_id;
}

static const GLFWDragSourceItem *
drag_item(const char *mime) {
    for (size_t i = 0; i < _glfw.drag.item_count; i++)
        if (strcmp(_glfw.drag.items[i].mime_type, mime) == 0) return _glfw.drag.items + i;
    return NULL;
}

static const GLFWDragSourceItem *
text_item(void) {
    const GLFWDragSourceItem *ans = drag_item("text/plain;charset=utf-8");
    if (!ans) ans = drag_item("text/plain");
    if (!ans) ans = drag_item("text/uri-list");
    return ans;
}

// The format named for a MIME type, for drops onto windows of kitty
static UINT
own_format(const char *mime) {
    return RegisterClipboardFormatA(mime);
}

// The data of the drag for mime, read from the application when not given
// with the drag. Owned by the data object.
static bool
read_drag_data(DataObject *obj, const char *mime, const char **data, size_t *size) {
    for (size_t i = 0; i < obj->cache_count; i++) {
        if (strcmp(obj->cache[i].mime, mime) == 0) {
            *data = obj->cache[i].data;
            *size = obj->cache[i].size;
            return true;
        }
    }
    const GLFWDragSourceItem *it = is_current_drag(obj->instance_id) ? drag_item(mime) : NULL;
    if (!it) return false;
    const char *d = it->optional_data;
    size_t sz = it->data_size;
    _GLFWwindow *window = _glfwWindowForId(_glfw.drag.window_id);
    if (!d) {
        // Data that is not available yet, from clients, cannot be waited for
        GLFWDragEvent ev = {.type = GLFW_DRAG_DATA_REQUEST, .mime_type = it->mime_type};
        if (!window) return false;
        _glfwInputDragSourceRequest(window, &ev);
        if (ev.err_num) return false;
        d = ev.data;
        sz = ev.data_sz;
    }
    CachedData *c = realloc(obj->cache, (obj->cache_count + 1) * sizeof(obj->cache[0]));
    bool ok = false;
    if (c) {
        obj->cache = c;
        c += obj->cache_count;
        c->mime = _glfw_strdup(mime);
        c->data = malloc(sz ? sz : 1);
        c->size = sz;
        if (c->mime && c->data) {
            if (sz) memcpy(c->data, d, sz);
            obj->cache_count++;
            *data = c->data;
            *size = c->size;
            ok = true;
        } else {
            free(c->mime);
            free(c->data);
        }
    }
    // Tell the application that its data was read
    if (!it->optional_data && d && sz && window) {
        GLFWDragEvent ev = {.type = GLFW_DRAG_DATA_REQUEST, .mime_type = it->mime_type, .data = d, .data_sz = sz};
        _glfwInputDragSourceRequest(window, &ev);
    }
    return ok;
}

static bool
is_own_drag(IDataObject *data) {
    return source.data_object && data == &source.data_object->iface && is_current_drag(source.data_object->instance_id);
}

static bool
own_drag_data(const char *mime, char **data, size_t *size) {
    const char *d;
    if (!source.data_object || !read_drag_data(source.data_object, mime, &d, size)) return false;
    if (!(*data = malloc(*size ? *size : 1))) return false;
    if (*size) memcpy(*data, d, *size);
    return true;
}

static int
hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The path of a file:// URI, C:\x for file:///C:/x and \\server\share\x for
// file://server/share/x, NULL if it is not one of a file on this computer
static char *
path_from_file_uri(const char *uri, size_t len) {
    if (len < 8 || strncmp(uri, "file://", 7) != 0) return NULL;
    const char *p = uri + 7, *end = uri + len;
    const char *slash = memchr(p, '/', end - p);
    if (!slash) return NULL;
    const size_t host_len = slash - p;
    const bool local = !host_len || (host_len == 9 && strncmp(p, "localhost", 9) == 0);
    char *ans = malloc(len + 3);
    if (!ans) return NULL;
    size_t n = 0;
    if (local) p = slash + 1;
    else {
        ans[n++] = '\\';
        ans[n++] = '\\';
    }
    for (; p < end; p++) {
        int h, l;
        if (*p == '%' && p + 2 < end && (h = hex_value(p[1])) > -1 && (l = hex_value(p[2])) > -1) {
            ans[n++] = (char)(h * 16 + l);
            p += 2;
        } else if (*p == '?' || *p == '#') break;
        else ans[n++] = *p == '/' ? '\\' : *p;
    }
    ans[n] = 0;
    // Paths on this computer have drives, others are of other systems
    const bool has_drive = n >= 2 && ans[1] == ':' && ((ans[0] | 0x20) >= 'a' && (ans[0] | 0x20) <= 'z');
    if ((local && !has_drive) || memchr(ans, 0, n)) {
        free(ans);
        return NULL;
    }
    return ans;
}

// CF_HDROP for the files of a text/uri-list
static HGLOBAL
hdrop_from_uri_list(const char *list, size_t size) {
    WCHAR **paths = NULL;
    size_t count = 0, chars = 0;
    const char *p = list, *end = list + size;
    while (p < end) {
        const char *eol = memchr(p, '\n', end - p);
        const char *line_end = eol ? eol : end;
        size_t len = line_end - p;
        while (len && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len && p[0] != '#') {
            char *path = path_from_file_uri(p, len);
            WCHAR *wpath = path ? _glfwWideFromUTF8(path) : NULL;
            free(path);
            WCHAR **np = wpath ? realloc(paths, (count + 1) * sizeof(paths[0])) : NULL;
            if (np) {
                paths = np;
                paths[count++] = wpath;
                chars += wcslen(wpath) + 1;
            } else free(wpath);
        }
        p = line_end + 1;
    }
    HGLOBAL ans = NULL;
    if (count && (ans = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + (chars + 1) * sizeof(WCHAR)))) {
        DROPFILES *df = GlobalLock(ans);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        WCHAR *dest = (WCHAR *)(df + 1);
        for (size_t i = 0; i < count; i++) {
            const size_t len = wcslen(paths[i]) + 1;
            memcpy(dest, paths[i], len * sizeof(WCHAR));
            dest += len;
        }
        GlobalUnlock(ans);
    }
    for (size_t i = 0; i < count; i++) free(paths[i]);
    free(paths);
    return ans;
}

static bool
uri_list_has_files(void) {
    const GLFWDragSourceItem *it = drag_item("text/uri-list");
    if (!it) return false;
    // Data that is given later is assumed to have files
    if (!it->optional_data) return true;
    HGLOBAL g = hdrop_from_uri_list(it->optional_data, it->data_size);
    if (g) GlobalFree(g);
    return g != NULL;
}

// The formats in which the drag is offered, the most specific first
static size_t
offered_formats(FORMATETC *ans, size_t capacity) {
    size_t n = 0;
#define add(cf) \
    if (n < capacity && (cf)) ans[n++] = (FORMATETC){.cfFormat = (cf), .dwAspect = DVASPECT_CONTENT, .lindex = -1, .tymed = TYMED_HGLOBAL};
    if (uri_list_has_files()) add(CF_HDROP);
    if (text_item()) add(CF_UNICODETEXT);
    for (size_t i = 0; i < _glfw.drag.item_count; i++) add(own_format(_glfw.drag.items[i].mime_type));
#undef add
    return n;
}

// IDataObject {{{
#define obj_of(self) ((DataObject *)(self))

static HRESULT STDMETHODCALLTYPE
do_query_interface(IDataObject *self, REFIID riid, void **ans) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDataObject)) {
        *ans = self;
        IDataObject_AddRef(self);
        return S_OK;
    }
    *ans = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE
do_add_ref(IDataObject *self) {
    return InterlockedIncrement(&obj_of(self)->refcount);
}

static ULONG STDMETHODCALLTYPE
do_release(IDataObject *self) {
    DataObject *obj = obj_of(self);
    const LONG ans = InterlockedDecrement(&obj->refcount);
    if (!ans) {
        for (size_t i = 0; i < obj->stored_count; i++) ReleaseStgMedium(&obj->stored[i].medium);
        free(obj->stored);
        for (size_t i = 0; i < obj->cache_count; i++) {
            free(obj->cache[i].mime);
            free(obj->cache[i].data);
        }
        free(obj->cache);
        free(obj);
    }
    return ans;
}

static StoredFormat *
stored_format(DataObject *obj, CLIPFORMAT cf) {
    for (size_t i = 0; i < obj->stored_count; i++)
        if (obj->stored[i].fmt.cfFormat == cf) return obj->stored + i;
    return NULL;
}

static HGLOBAL
duplicate_global(HGLOBAL g) {
    const void *src = GlobalLock(g);
    if (!src) return NULL;
    HGLOBAL ans = _glfwGlobalFromDataWin32(src, GlobalSize(g));
    GlobalUnlock(g);
    return ans;
}

// The data for a format, NULL if it is not offered
static HGLOBAL
data_for_format(DataObject *obj, CLIPFORMAT cf, bool only_check) {
    if (!is_current_drag(obj->instance_id)) return NULL;
    const char *d;
    size_t sz;
    if (cf == CF_UNICODETEXT) {
        const GLFWDragSourceItem *it = text_item();
        if (!it) return NULL;
        if (only_check) return (HGLOBAL)1;
        return read_drag_data(obj, it->mime_type, &d, &sz) ? _glfwGlobalFromTextWin32(d, sz) : NULL;
    }
    if (cf == CF_HDROP) {
        if (!uri_list_has_files()) return NULL;
        if (only_check) return (HGLOBAL)1;
        return read_drag_data(obj, "text/uri-list", &d, &sz) ? hdrop_from_uri_list(d, sz) : NULL;
    }
    for (size_t i = 0; i < _glfw.drag.item_count; i++) {
        const char *mime = _glfw.drag.items[i].mime_type;
        if (own_format(mime) != cf) continue;
        if (only_check) return (HGLOBAL)1;
        return read_drag_data(obj, mime, &d, &sz) ? _glfwGlobalFromDataWin32(d, sz) : NULL;
    }
    return NULL;
}

static HRESULT
check_format(const FORMATETC *fmt) {
    if (fmt->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
    if (!(fmt->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
do_get_data(IDataObject *self, FORMATETC *fmt, STGMEDIUM *medium) {
    DataObject *obj = obj_of(self);
    memset(medium, 0, sizeof(*medium));
    HRESULT hr = check_format(fmt);
    if (hr != S_OK) return hr;
    HGLOBAL g = NULL;
    StoredFormat *sf = stored_format(obj, fmt->cfFormat);
    if (sf) g = duplicate_global(sf->medium.hGlobal);
    else g = data_for_format(obj, fmt->cfFormat, false);
    if (!g) return DV_E_FORMATETC;
    medium->tymed = TYMED_HGLOBAL;
    medium->hGlobal = g;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
do_get_data_here(IDataObject *self UNUSED, FORMATETC *fmt UNUSED, STGMEDIUM *medium UNUSED) {
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE
do_query_get_data(IDataObject *self, FORMATETC *fmt) {
    HRESULT hr = check_format(fmt);
    if (hr != S_OK) return hr;
    if (stored_format(obj_of(self), fmt->cfFormat) || data_for_format(obj_of(self), fmt->cfFormat, true)) return S_OK;
    return DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE
do_get_canonical_format_etc(IDataObject *self UNUSED, FORMATETC *in UNUSED, FORMATETC *out) {
    out->ptd = NULL;
    return DATA_S_SAMEFORMATETC;
}

static HRESULT STDMETHODCALLTYPE
do_set_data(IDataObject *self, FORMATETC *fmt, STGMEDIUM *medium, BOOL release) {
    DataObject *obj = obj_of(self);
    if (fmt->tymed != TYMED_HGLOBAL || medium->tymed != TYMED_HGLOBAL) return E_NOTIMPL;
    STGMEDIUM m = {.tymed = TYMED_HGLOBAL};
    if (release) m = *medium;
    else if (!(m.hGlobal = duplicate_global(medium->hGlobal))) return E_OUTOFMEMORY;
    StoredFormat *sf = stored_format(obj, fmt->cfFormat);
    if (sf) ReleaseStgMedium(&sf->medium);
    else {
        StoredFormat *n = realloc(obj->stored, (obj->stored_count + 1) * sizeof(obj->stored[0]));
        if (!n) {
            if (!release) ReleaseStgMedium(&m);
            return E_OUTOFMEMORY;
        }
        obj->stored = n;
        sf = obj->stored + obj->stored_count++;
    }
    sf->fmt = *fmt;
    sf->fmt.ptd = NULL;
    sf->medium = m;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
do_enum_format_etc(IDataObject *self, DWORD direction, IEnumFORMATETC **ans) {
    DataObject *obj = obj_of(self);
    *ans = NULL;
    if (direction != DATADIR_GET) return E_NOTIMPL;
    const size_t capacity = _glfw.drag.item_count + 2 + obj->stored_count;
    FORMATETC *fmts = calloc(capacity, sizeof(FORMATETC));
    if (!fmts) return E_OUTOFMEMORY;
    size_t n = is_current_drag(obj->instance_id) ? offered_formats(fmts, capacity) : 0;
    for (size_t i = 0; i < obj->stored_count && n < capacity; i++) fmts[n++] = obj->stored[i].fmt;
    HRESULT hr = SHCreateStdEnumFmtEtc((UINT)n, fmts, ans);
    free(fmts);
    return hr;
}

static HRESULT STDMETHODCALLTYPE
do_dadvise(IDataObject *self UNUSED, FORMATETC *fmt UNUSED, DWORD flags UNUSED, IAdviseSink *sink UNUSED, DWORD *conn UNUSED) {
    return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE
do_dunadvise(IDataObject *self UNUSED, DWORD conn UNUSED) {
    return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE
do_enum_dadvise(IDataObject *self UNUSED, IEnumSTATDATA **ans UNUSED) {
    return OLE_E_ADVISENOTSUPPORTED;
}

static IDataObjectVtbl data_object_vtbl = {
    .QueryInterface = do_query_interface,
    .AddRef = do_add_ref,
    .Release = do_release,
    .GetData = do_get_data,
    .GetDataHere = do_get_data_here,
    .QueryGetData = do_query_get_data,
    .GetCanonicalFormatEtc = do_get_canonical_format_etc,
    .SetData = do_set_data,
    .EnumFormatEtc = do_enum_format_etc,
    .DAdvise = do_dadvise,
    .DUnadvise = do_dunadvise,
    .EnumDAdvise = do_enum_dadvise,
};
#undef obj_of
// }}}

// IDropSource {{{
static HRESULT STDMETHODCALLTYPE
ds_query_interface(IDropSource *self, REFIID riid, void **ans) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDropSource)) {
        *ans = self;
        IDropSource_AddRef(self);
        return S_OK;
    }
    *ans = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE
ds_add_ref(IDropSource *self) {
    return InterlockedIncrement(&((DropSource *)self)->refcount);
}

static ULONG STDMETHODCALLTYPE
ds_release(IDropSource *self) {
    const LONG ans = InterlockedDecrement(&((DropSource *)self)->refcount);
    if (!ans) free(self);
    return ans;
}

static HRESULT STDMETHODCALLTYPE
ds_query_continue_drag(IDropSource *self UNUSED, BOOL escape_pressed, DWORD key_state) {
    // The application can cancel the drag or start another one
    if (escape_pressed) source.escaped = true;
    if (escape_pressed || !source.data_object || !is_current_drag(source.data_object->instance_id)) return DRAGDROP_S_CANCEL;
    if (!(key_state & MK_LBUTTON)) return DRAGDROP_S_DROP;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
ds_give_feedback(IDropSource *self UNUSED, DWORD effect UNUSED) {
    return DRAGDROP_S_USEDEFAULTCURSORS;
}

static IDropSourceVtbl drop_source_vtbl = {
    .QueryInterface = ds_query_interface,
    .AddRef = ds_add_ref,
    .Release = ds_release,
    .QueryContinueDrag = ds_query_continue_drag,
    .GiveFeedback = ds_give_feedback,
};
// }}}

// The image shown under the cursor while dragging, set with the drag image helper of the shell
static void
set_drag_image(DataObject *obj) {
    const Thumbnail *img = &source.thumbnail;
    if (!img->pixels || img->width <= 0 || img->height <= 0) return;
    BITMAPINFO bi = {
        .bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER), .biWidth = img->width, .biHeight = -img->height, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    void *bits = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!bitmap) return;
    // From RGBA to premultiplied BGRA
    const unsigned char *src = img->pixels;
    unsigned char *dest = bits;
    for (size_t i = 0; i < (size_t)img->width * img->height; i++, src += 4, dest += 4) {
        const unsigned a = src[3];
        dest[0] = (unsigned char)(src[2] * a / 255);
        dest[1] = (unsigned char)(src[1] * a / 255);
        dest[2] = (unsigned char)(src[0] * a / 255);
        dest[3] = (unsigned char)a;
    }
    IDragSourceHelper *helper = NULL;
    bool owned = false;
    if (SUCCEEDED(CoCreateInstance(&CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, &IID_IDragSourceHelper, (void **)&helper))) {
        // Below and to the right of the cursor, as on other platforms
        SHDRAGIMAGE di = {.sizeDragImage = {img->width, img->height}, .ptOffset = {-10, -10}, .hbmpDragImage = bitmap, .crColorKey = CLR_NONE};
        owned = SUCCEEDED(IDragSourceHelper_InitializeFromBitmap(helper, &di, &obj->iface));
        IDragSourceHelper_Release(helper);
    }
    if (!owned) DeleteObject(bitmap);
}

static void
free_thumbnail(void) {
    free(source.thumbnail.pixels);
    memset(&source.thumbnail, 0, sizeof(source.thumbnail));
}

static DWORD
allowed_effects(void) {
    DWORD ans = 0;
    if (_glfw.drag.operations & (GLFW_DRAG_OPERATION_COPY | GLFW_DRAG_OPERATION_GENERIC)) ans |= DROPEFFECT_COPY;
    if (_glfw.drag.operations & (GLFW_DRAG_OPERATION_MOVE | GLFW_DRAG_OPERATION_GENERIC)) ans |= DROPEFFECT_MOVE;
    return ans ? ans : DROPEFFECT_COPY;
}

static GLFWDragOperationType
operation_for_effect(DWORD effect) {
    if (effect & DROPEFFECT_MOVE) return GLFW_DRAG_OPERATION_MOVE;
    if (effect & DROPEFFECT_COPY) return GLFW_DRAG_OPERATION_COPY;
    if (effect & DROPEFFECT_LINK) return GLFW_DRAG_OPERATION_GENERIC;
    return GLFW_DRAG_OPERATION_NONE;
}

// Called by the helper window for WM_KITTY_START_DRAG
void
_glfwRunDragWin32(GLFWid instance_id) {
    if (!is_current_drag(instance_id)) return;
    if (source.running) {
        source.queued_instance_id = instance_id;
        return;
    }
    _GLFWwindow *window = _glfwWindowForId(_glfw.drag.window_id);
    DataObject *obj = calloc(1, sizeof(DataObject));
    DropSource *ds = calloc(1, sizeof(DropSource));
    if (!window || !obj || !ds) {
        free(obj);
        free(ds);
        if (window) {
            GLFWDragEvent ev = {.type = GLFW_DRAG_CANCELLED};
            _glfwInputDragSourceRequest(window, &ev);
        }
        _glfwFreeDragSourceData();
        return;
    }
    obj->iface.lpVtbl = &data_object_vtbl;
    obj->refcount = 1;
    obj->instance_id = instance_id;
    ds->iface.lpVtbl = &drop_source_vtbl;
    ds->refcount = 1;
    set_drag_image(obj);
    source.running = true;
    source.escaped = false;
    source.data_object = obj;
    DWORD effect = DROPEFFECT_NONE;
    _glfwModalLoopWin32(true);
    const HRESULT hr = DoDragDrop(&obj->iface, &ds->iface, allowed_effects(), &effect);
    _glfwModalLoopWin32(false);
    source.running = false;
    source.data_object = NULL;
    // Unless the application ended the drag. As on macOS, a drag released
    // where no target accepted it is dropped there, which, for example, moves
    // a dragged tab to a new OS window.
    if (is_current_drag(instance_id)) {
        if ((window = _glfwWindowForId(_glfw.drag.window_id))) {
            if (source.escaped) {
                GLFWDragEvent ev = {.type = GLFW_DRAG_CANCELLED};
                _glfwInputDragSourceRequest(window, &ev);
            } else {
                const GLFWDragOperationType action = hr == DRAGDROP_S_DROP ? operation_for_effect(effect) : GLFW_DRAG_OPERATION_NONE;
                GLFWDragEvent ev = {.type = GLFW_DRAG_DROPPED, .action = action, .drop_maybe_a_cancel = action == GLFW_DRAG_OPERATION_NONE};
                _glfwInputDragSourceRequest(window, &ev);
                if (is_current_drag(instance_id) && (window = _glfwWindowForId(_glfw.drag.window_id))) {
                    GLFWDragEvent fev = {.type = GLFW_DRAG_FINSHED, .action = action, .action_confirmed = true};
                    _glfwInputDragSourceRequest(window, &fev);
                }
            }
        }
        _glfwFreeDragSourceData();
    }
    IDataObject_Release(&obj->iface);
    IDropSource_Release(&ds->iface);
    if (source.queued_instance_id) {
        const GLFWid queued = source.queued_instance_id;
        source.queued_instance_id = 0;
        if (is_current_drag(queued)) PostMessageW(_glfw.win32.helper_window, WM_KITTY_START_DRAG, 0, (LPARAM)queued);
    }
}

int
_glfwPlatformStartDrag(_GLFWwindow *window UNUSED, const GLFWimage *thumbnail) {
    free_thumbnail();
    if (thumbnail && thumbnail->pixels && thumbnail->width > 0 && thumbnail->height > 0) {
        const size_t sz = (size_t)thumbnail->width * thumbnail->height * 4;
        if ((source.thumbnail.pixels = malloc(sz))) {
            memcpy(source.thumbnail.pixels, thumbnail->pixels, sz);
            source.thumbnail.width = thumbnail->width;
            source.thumbnail.height = thumbnail->height;
        }
    }
    if (!PostMessageW(_glfw.win32.helper_window, WM_KITTY_START_DRAG, 0, (LPARAM)_glfw.drag.instance_id)) {
        free_thumbnail();
        return EIO;
    }
    return 0;
}

void
_glfwPlatformCancelDrag(_GLFWwindow *window UNUSED) {
    // As on X11, a running drag sees that it was ended, in ds_query_continue_drag()
    if (!_glfw.drag.window_id) return;
    _GLFWwindow *drag_window = _glfwWindowForId(_glfw.drag.window_id);
    if (drag_window) {
        GLFWDragEvent ev = {.type = GLFW_DRAG_CANCELLED};
        _glfwInputDragSourceRequest(drag_window, &ev);
    }
    _glfwFreeDragSourceData();
}

void
_glfwPlatformFreeDragSourceData(void) {
    free_thumbnail();
}

int
_glfwPlatformDragDataReady(const char *mime_type UNUSED, const char *data UNUSED, size_t sz UNUSED, int type UNUSED) {
    // Data is only read when targets ask for it, see read_drag_data()
    return 0;
}

int
_glfwPlatformChangeDragImage(const GLFWimage *thumbnail UNUSED) {
    // The shell does not change the image of a drag once it has started
    return 0;
}
// }}}
