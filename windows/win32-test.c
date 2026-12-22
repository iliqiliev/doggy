/*
 * Tests for kitty/win32.c, build with make -C windows and run on Windows or in Wine
 *
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#include "../kitty/win32.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int failures;
#define check(x)                                                  \
    if (!(x)) {                                                   \
        failures++;                                               \
        fprintf(stderr, "Check failed at line %d: %s\n", __LINE__, #x); \
    }

int
main(void) {
    // The way a client creates the object, it must stay open until kitty has read it
    const char payload[] = "xxxPIXELDATAyyyyy";
    const size_t psz = sizeof(payload) - 1;
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)psz, L"Local\\kitty-win32-test-Здравей");
    check(m != NULL);
    char *view = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, psz);
    check(view != NULL);
    memcpy(view, payload, psz);
    UnmapViewOfFile(view);
    const char *name = "Local\\kitty-win32-test-Здравей";

    char *data;
    size_t sz;
    check(win32_read_shared_memory(name, 3, 9, 1000, &data, &sz) && sz == 9 && memcmp(data, "PIXELDATA", 9) == 0);
    free(data);
    // All of it, the size is rounded up to whole pages
    check(win32_read_shared_memory(name, 0, 0, 1u << 30, &data, &sz) && sz >= psz && sz % 4096 == 0 && memcmp(data, payload, psz) == 0);
    free(data);
    check(win32_read_shared_memory(name, 0, 0, 5, &data, &sz) && sz == 5 && memcmp(data, "xxxPI", 5) == 0);
    free(data);
    // Asking for more than there is gives what there is, offsets past the end nothing
    check(win32_read_shared_memory(name, 4090, 100, 1000, &data, &sz) && sz == 6);
    free(data);
    check(win32_read_shared_memory(name, 100000, 10, 1000, &data, &sz) && sz == 0);
    free(data);
    // Reading does not destroy it
    check(win32_read_shared_memory(name, 3, 5, 1000, &data, &sz) && sz == 5 && memcmp(data, "PIXEL", 5) == 0);
    free(data);
    CloseHandle(m); // the last handle, the object is gone
    errno = 0;
    check(!win32_read_shared_memory(name, 0, 0, 1000, &data, &sz) && errno == ENOENT && !data);
    check(!win32_read_shared_memory("\xff invalid UTF-8", 0, 0, 1000, &data, &sz) && errno == EINVAL);

    printf(failures ? "%d checks failed\n" : "win32: all checks passed\n", failures);
    return failures ? 1 : 0;
}
