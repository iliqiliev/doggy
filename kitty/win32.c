/*
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#include "win32.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static void
set_errno_from_last_error(void) {
    switch (GetLastError()) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_NAME: errno = ENOENT; break;
        case ERROR_ACCESS_DENIED: errno = EACCES; break;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY: errno = ENOMEM; break;
        default: errno = EIO; break;
    }
}

static WCHAR *
wide_from_utf8(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    WCHAR *ans = n > 0 ? malloc(n * sizeof(WCHAR)) : NULL;
    if (!ans || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, ans, n)) {
        free(ans);
        errno = n > 0 ? ENOMEM : EINVAL;
        return NULL;
    }
    return ans;
}

bool
win32_read_shared_memory(const char *name, size_t offset, size_t sz, size_t max_to_read, char **data, size_t *data_sz) {
    *data = NULL;
    *data_sz = 0;
    WCHAR *wname = wide_from_utf8(name);
    if (!wname) return false;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, wname);
    free(wname);
    if (!mapping) {
        set_errno_from_last_error();
        return false;
    }
    // Mapping all of it rather than from offset, as that would have to be a
    // multiple of the allocation granularity
    const char *view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) set_errno_from_last_error();
    CloseHandle(mapping); // the view keeps the object alive
    if (!view) return false;
    // A view is one region, as all its pages have the same protection
    MEMORY_BASIC_INFORMATION mbi;
    const size_t total = VirtualQuery(view, &mbi, sizeof(mbi)) ? mbi.RegionSize : 0;
    const size_t available = offset < total ? total - offset : 0;
    if (!sz || sz > available) sz = available;
    if (sz > max_to_read) sz = max_to_read;
    bool ok = true;
    if ((*data = malloc(sz ? sz : 1))) {
        if (sz) memcpy(*data, view + offset, sz);
        *data_sz = sz;
    } else {
        errno = ENOMEM;
        ok = false;
    }
    UnmapViewOfFile(view);
    return ok;
}
