/*
 * compat.c
 *
 * Distributed under terms of the GPL3 license.
 */

#define WIN32_LEAN_AND_MEAN
#include "compat.h"
#include "dlfcn.h"
#include "sys/mman.h"
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#include <stdarg.h>

static int
set_errno_from_last_error(void) {
    switch (GetLastError()) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_NAME: errno = ENOENT; break;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS: errno = EEXIST; break;
        case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
        case ERROR_NO_UNICODE_TRANSLATION: errno = EILSEQ; break;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION: errno = EACCES; break;
        case ERROR_INVALID_HANDLE: errno = EBADF; break;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
        case ERROR_COMMITMENT_LIMIT: errno = ENOMEM; break;
        case ERROR_DISK_FULL: errno = ENOSPC; break;
        case ERROR_INVALID_PARAMETER: errno = EINVAL; break;
        default: errno = EIO; break;
    }
    return -1;
}

// Environment and strings {{{
int
setenv(const char *name, const char *value, int overwrite) {
    if (!overwrite && getenv(name)) return 0;
    const errno_t ret = _putenv_s(name, value);
    if (ret) errno = ret;
    return ret ? -1 : 0;
}

int
unsetenv(const char *name) {
    return setenv(name, "", 1);
}

char *
strndup(const char *s, size_t n) {
    const size_t len = strnlen(s, n);
    char *ans = malloc(len + 1);
    if (ans) {
        memcpy(ans, s, len);
        ans[len] = 0;
    }
    return ans;
}

char *
stpcpy(char *dest, const char *src) {
    const size_t len = strlen(src);
    memcpy(dest, src, len + 1);
    return dest + len;
}

void *
memmem(const void *haystack, size_t hlen, const void *needle, size_t nlen) {
    if (!nlen) return (void *)haystack;
    const char *p = haystack;
    while (hlen >= nlen) {
        const char *q = memchr(p, *(const char *)needle, hlen - nlen + 1);
        if (!q) break;
        if (memcmp(q, needle, nlen) == 0) return (void *)q;
        hlen -= (q - p) + 1;
        p = q + 1;
    }
    return NULL;
}

void *
memrchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    while (n--) {
        if (p[n] == (unsigned char)c) return (void *)(p + n);
    }
    return NULL;
}
// }}}

void
explicit_bzero(void *s, size_t n) {
    SecureZeroMemory(s, n);
}

// Files {{{
// POSIX code expects files to be binary, fopen(path, "r") included, so make
// that the default of the C runtime, for the whole process. Python always
// gives the mode of the files it opens.
__attribute__((constructor)) static void
set_binary_mode(void) {
    _set_fmode(_O_BINARY);
}

int
compat_open(const char *path, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (n <= 0) return set_errno_from_last_error();
    WCHAR *wpath = malloc(n * sizeof(WCHAR));
    if (!wpath) {
        errno = ENOMEM;
        return -1;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, n);
    DWORD access = 0, disposition, attrs = FILE_ATTRIBUTE_NORMAL;
    switch (flags & (_O_RDONLY | _O_WRONLY | _O_RDWR)) {
        case _O_WRONLY: access = GENERIC_WRITE; break;
        case _O_RDWR: access = GENERIC_READ | GENERIC_WRITE; break;
        default: access = GENERIC_READ; break;
    }
    if ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) disposition = CREATE_NEW;
    else if ((flags & (O_CREAT | O_TRUNC)) == (O_CREAT | O_TRUNC)) disposition = CREATE_ALWAYS;
    else if (flags & O_CREAT) disposition = OPEN_ALWAYS;
    else if (flags & O_TRUNC) disposition = TRUNCATE_EXISTING;
    else disposition = OPEN_EXISTING;
    if ((flags & O_CREAT) && !(mode & _S_IWRITE)) attrs = FILE_ATTRIBUTE_READONLY;
    if (flags & _O_SHORT_LIVED) attrs = FILE_ATTRIBUTE_TEMPORARY;
    if (flags & _O_TEMPORARY) {
        attrs |= FILE_FLAG_DELETE_ON_CLOSE;
        access |= DELETE;
    }
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .bInheritHandle = !(flags & _O_NOINHERIT)};
    HANDLE h = CreateFileW(wpath, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, disposition, attrs, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return set_errno_from_last_error();
    const int fd = _open_osfhandle((intptr_t)h, flags & (_O_APPEND | _O_RDONLY | _O_TEXT));
    if (fd < 0) {
        CloseHandle(h);
        errno = EMFILE;
        return -1;
    }
    if (!(flags & _O_TEXT)) _setmode(fd, _O_BINARY);
    return fd;
}

ssize_t
readlink(const char *path, char *buf, size_t sz) {
    (void)path; (void)buf; (void)sz;
    errno = EINVAL;
    return -1;
}

int
mkostemp(char *name_template, int flags) {
    const size_t len = strlen(name_template);
    if (len < 6 || strcmp(name_template + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789"; // the filesystem is case insensitive
    for (int attempt = 0; attempt < 100; attempt++) {
        unsigned char r[6];
        arc4random_buf(r, sizeof(r));
        for (size_t i = 0; i < sizeof(r); i++) name_template[len - 6 + i] = chars[r[i] % (sizeof(chars) - 1)];
        const int fd = open(name_template, flags | O_CREAT | O_EXCL | O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
        if (fd != -1 || errno != EEXIST) return fd;
    }
    return -1;
}

static ssize_t
positioned_io(int fd, void *buf, size_t count, off_t offset, bool is_write) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    // Reads and writes at an offset also move the file pointer on Windows, restore it, as POSIX requires
    LARGE_INTEGER pos, zero = {0};
    if (!SetFilePointerEx(h, zero, &pos, FILE_CURRENT)) return set_errno_from_last_error();
    OVERLAPPED o = {.Offset = (DWORD)offset, .OffsetHigh = (DWORD)((uint64_t)offset >> 32)};
    const DWORD sz = count > 0x40000000 ? 0x40000000 : (DWORD)count;
    DWORD n = 0;
    const BOOL ok = is_write ? WriteFile(h, buf, sz, &n, &o) : ReadFile(h, buf, sz, &n, &o);
    const DWORD err = ok ? 0 : GetLastError();
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    if (ok) return n;
    if (!is_write && err == ERROR_HANDLE_EOF) return 0;
    SetLastError(err);
    return set_errno_from_last_error();
}

ssize_t
pread(int fd, void *buf, size_t count, off_t offset) {
    return positioned_io(fd, buf, count, offset, false);
}

ssize_t
pwrite(int fd, const void *buf, size_t count, off_t offset) {
    return positioned_io(fd, (void *)buf, count, offset, true);
}

int
fsync(int fd) {
    return _commit(fd);
}
// }}}

// Memory {{{
int
posix_memalign(void **ans, size_t alignment, size_t size) {
    void *p = _aligned_malloc(size ? size : 1, alignment);
    if (!p) return ENOMEM;
    *ans = p;
    return 0;
}

void
free_aligned(void *p) {
    _aligned_free(p);
}

long
sysconf(int name) {
    if (name == _SC_PAGESIZE) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        // Offsets passed to mmap() must be multiples of this, not of the page size
        return (long)si.dwAllocationGranularity;
    }
    errno = EINVAL;
    return -1;
}

int
set_current_thread_name(const char *name) {
    wchar_t wname[64];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, sizeof(wname) / sizeof(wname[0]))) return EINVAL;
    return FAILED(SetThreadDescription(GetCurrentThread(), wname)) ? EINVAL : 0;
}

void *
mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    if (addr || !length) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    const bool writable = prot & PROT_WRITE, copy_on_write = writable && (flags & MAP_PRIVATE);
    HANDLE file = INVALID_HANDLE_VALUE; // backed by the page file
    uint64_t size = length;
    if (flags & MAP_ANON) offset = 0;
    else {
        file = (HANDLE)_get_osfhandle(fd);
        if (file == INVALID_HANDLE_VALUE) {
            errno = EBADF;
            return MAP_FAILED;
        }
        size = 0; // the size of the file
    }
    const DWORD protect = file == INVALID_HANDLE_VALUE ? PAGE_READWRITE : (copy_on_write ? PAGE_WRITECOPY : (writable ? PAGE_READWRITE : PAGE_READONLY));
    HANDLE mapping = CreateFileMappingW(file, NULL, protect, (DWORD)(size >> 32), (DWORD)size, NULL);
    if (!mapping) {
        set_errno_from_last_error();
        return MAP_FAILED;
    }
    const DWORD access = file != INVALID_HANDLE_VALUE && copy_on_write ? FILE_MAP_COPY : (writable ? FILE_MAP_WRITE : FILE_MAP_READ);
    void *ans = MapViewOfFile(mapping, access, (DWORD)((uint64_t)offset >> 32), (DWORD)offset, length);
    if (!ans) set_errno_from_last_error();
    CloseHandle(mapping); // the view keeps it alive
    return ans ? ans : MAP_FAILED;
}

int
munmap(void *addr, size_t length) {
    (void)length;
    return UnmapViewOfFile(addr) ? 0 : set_errno_from_last_error();
}

int
mlock(const void *addr, size_t len) {
    return VirtualLock((void *)addr, len) ? 0 : set_errno_from_last_error();
}

int
munlock(const void *addr, size_t len) {
    return VirtualUnlock((void *)addr, len) ? 0 : set_errno_from_last_error();
}
// }}}

void
arc4random_buf(void *buf, size_t n) {
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) abort();
}

// Dynamic libraries {{{
static _Thread_local DWORD dl_error;

void *
dlopen(const char *path, int flags) {
    (void)flags;
    HMODULE ans = path ? LoadLibraryA(path) : GetModuleHandleW(NULL);
    if (!ans) dl_error = GetLastError();
    return ans;
}

void *
dlsym(void *handle, const char *name) {
    void *ans = (void *)GetProcAddress(handle, name);
    if (!ans) dl_error = GetLastError();
    return ans;
}

int
dlclose(void *handle) {
    if (FreeLibrary(handle)) return 0;
    dl_error = GetLastError();
    return -1;
}

char *
dlerror(void) {
    static _Thread_local char buf[256];
    if (!dl_error) return NULL;
    if (!FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, dl_error, 0, buf, sizeof(buf), NULL))
        snprintf(buf, sizeof(buf), "error code: %lu", dl_error);
    dl_error = 0;
    return buf;
}
// }}}
